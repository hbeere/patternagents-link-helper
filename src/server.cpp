// SPDX-License-Identifier: GPL-2.0-or-later
//
// Threading: everything here runs on the thread that calls Server::run(). Link is only used through
// its application-thread API; its own networking thread is internal to the SDK.
#include "server.hpp"
#include "protocol.hpp"

#include <ableton/Link.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <optional>

namespace
{

using asio::ip::tcp;
using protocol::JsonValue;

constexpr double kQuantum = 4.0;
constexpr double kInitialBpm = 120.0;
constexpr double kMinBpm = 20.0; // Link clamps to this range; reject rather than silently clamp.
constexpr double kMaxBpm = 999.0;
constexpr auto kHandshakeTimeout = std::chrono::seconds(5);
constexpr auto kClosingTimeout = std::chrono::seconds(2);
// Browsers answer pings even for a hidden or frozen tab, so silence means the client is gone.
constexpr auto kPingInterval = std::chrono::seconds(5);
constexpr int kMaxSilentPings = 2;
constexpr size_t kMaxUnsentBytes = 65536; // A client this far behind has stopped reading.
constexpr int kCloseBusy = 4000; // Application-range close code: another client is active.

void logLine(const std::string& message)
{
  std::fprintf(stderr, "[link-helper] %s\n", message.c_str());
  std::fflush(stderr);
}

// Link drops a peer's play state when it arrives before this instance has joined that peer's
// session, and never delivers it again while it stays unchanged. Turning sync on later is also slow:
// it waits for the next timing update, up to 30 s. Reading the states already held for the session's
// peers fixes both. The SDK has no public call for this, so this uses its protected members. Recheck
// when moving LINK_COMMIT.
class PlayingLink : public ableton::Link
{
private:
  struct Access : Controller
  {
    static auto io() { return &Access::mIo; }
    static auto peers() { return &Access::mPeers; }
    static auto session() { return &Access::mSessionId; }
    static auto reset() { return &Access::resetSessionStartStopState; }
    static auto handle() { return &Access::handleStartStopStateFromSession; }
  };

public:
  using ableton::Link::Link;

  // `refresh` also re-applies a state that was received while sync was off.
  void adoptPeerPlayState(bool refresh)
  {
    auto& controller = mController;
    (controller.*Access::io())->async([&controller, refresh] { // Link's own thread owns this state.
      const auto session = controller.*Access::session();
      const auto peers = (controller.*Access::peers()).sessionPeers(session);
      if (refresh && !peers.empty())
      {
        (controller.*Access::reset())();
      }
      for (const auto& peer : peers)
      {
        // Ignored unless newer than what is already known.
        (controller.*Access::handle())(session, peer.first.startStopState());
      }
    });
  }
};

// One client's participation in Link. Created per connection so a departing tab leaves the Link
// session and cannot hand its transport state to the next tab.
class LinkClient
{
public:
  // `onChange` runs on Link's thread whenever the session changes.
  LinkClient(bool offline, std::function<void()> onChange)
    : mLink(kInitialBpm)
  {
    mLink.setNumPeersCallback([onChange](size_t) { onChange(); });
    mLink.setTempoCallback([onChange](double) { onChange(); });
    mLink.setStartStopCallback([onChange](bool) { onChange(); });
    mLink.enable(!offline);
  }

  size_t peers() const { return mLink.numPeers(); }

  // `id` is echoed exactly as the client wrote it.
  std::string sample(const std::string& id)
  {
    if (mLink.isStartStopSyncEnabled())
    {
      mLink.adoptPeerPlayState(false);
    }
    const auto state = mLink.captureAppSessionState();
    const auto now = mLink.clock().micros();
    // Without start/stop sync Link's flag is only a stale local value, not the session's.
    const bool playing = mLink.isStartStopSyncEnabled() && state.isPlaying();
    char fields[160];
    std::snprintf(fields,
                  sizeof fields,
                  ",\"bpm\":%.17g,\"beat\":%.17g,\"playing\":%s,\"peers\":%zu}",
                  state.tempo(),
                  state.beatAtTime(now, kQuantum),
                  playing ? "true" : "false",
                  mLink.numPeers());
    return "{\"type\":\"state\",\"id\":" + id + fields;
  }

  void setTempo(double bpm)
  {
    auto state = mLink.captureAppSessionState();
    state.setTempo(bpm, mLink.clock().micros());
    mLink.commitAppSessionState(state);
  }

  void setSync(bool enabled)
  {
    const bool turnedOn = enabled && !mLink.isStartStopSyncEnabled();
    mLink.enableStartStopSync(enabled);
    if (turnedOn)
    {
      mLink.adoptPeerPlayState(true);
    }
  }

  bool setPlaying(bool playing)
  {
    if (!mLink.isStartStopSyncEnabled())
    {
      return false;
    }
    auto state = mLink.captureAppSessionState();
    state.setIsPlaying(playing, mLink.clock().micros());
    mLink.commitAppSessionState(state);
    return true;
  }

private:
  PlayingLink mLink;
};

class Connection;

// What a connection needs from the server.
struct Owner
{
  virtual ~Owner() = default;
  virtual const Options& options() const = 0;
  virtual bool claim(const std::shared_ptr<Connection>& connection) = 0; // False: busy.
  virtual void release(const Connection* connection) = 0; // Idempotent.
  virtual void handle(Connection& connection, const std::string& text) = 0;
};

// One TCP connection: handshake, then frames, then a short wait for the other side to hang up.
class Connection : public std::enable_shared_from_this<Connection>
{
public:
  Connection(Owner& owner, tcp::socket socket)
    : mOwner(owner)
    , mSocket(std::move(socket))
    , mDeadline(mSocket.get_executor())
  {
  }

  void start()
  {
    setDeadline(kHandshakeTimeout);
    read();
  }

  void sendText(const std::string& text) { write(protocol::frame(protocol::kText, text)); }

  void kill()
  {
    mState = State::Closed;
    mOwner.release(this);
    std::error_code ignored;
    mSocket.close(ignored);
    mDeadline.cancel();
  }

private:
  enum class State
  {
    Handshake,
    Open,
    Closing,
    Closed,
  };

  void setDeadline(std::chrono::seconds delay)
  {
    mDeadline.expires_after(delay);
    mDeadline.async_wait([self = shared_from_this()](std::error_code error) {
      if (!error && self->mState != State::Open)
      {
        self->kill();
      }
    });
  }

  // Frees the slot when a client vanishes without closing its connection.
  void keepAlive()
  {
    mDeadline.expires_after(kPingInterval);
    mDeadline.async_wait([self = shared_from_this()](std::error_code error) {
      if (error || self->mState != State::Open)
      {
        return;
      }
      if (self->mSilentPings >= kMaxSilentPings)
      {
        logLine("dropped a client that stopped answering");
        self->kill();
        return;
      }
      ++self->mSilentPings;
      self->write(protocol::frame(protocol::kPing, {}));
      if (self->mState == State::Open)
      {
        self->keepAlive();
      }
    });
  }

  void read()
  {
    mSocket.async_read_some(
      asio::buffer(mChunk), [self = shared_from_this()](std::error_code error, size_t size) {
        if (self->mState == State::Closed)
        {
          return;
        }
        if (error)
        {
          self->kill();
          return;
        }
        self->receive({self->mChunk.data(), size});
        if (self->mState != State::Closed)
        {
          self->read();
        }
      });
  }

  void receive(std::string_view bytes)
  {
    if (mState == State::Handshake)
    {
      mRequest.append(bytes);
      const size_t end = mRequest.find("\r\n\r\n", mRequest.size() - std::min(mRequest.size(), bytes.size() + 3));
      if (end != std::string::npos)
      {
        shake(std::string_view(mRequest).substr(0, end + 4));
        mReader.append(std::string_view(mRequest).substr(end + 4));
        mRequest = {};
        readFrames();
      }
      else if (mRequest.size() > protocol::kMaxRequestBytes)
      {
        finish(protocol::httpError(431));
      }
    }
    else if (mState == State::Open)
    {
      mSilentPings = 0;
      mReader.append(bytes);
      readFrames();
    }
    // Closing: discard. Unread bytes would turn the close into a reset and lose the close code.
  }

  void shake(std::string_view request)
  {
    const auto answer = protocol::answerHandshake(request, mOwner.options().allowedOrigins);
    if (answer.status != 101)
    {
      logLine(answer.status == 403
                ? "rejected origin: " + (answer.origin.empty() ? "(none)" : answer.origin.substr(0, 200))
                : "rejected a request that is not a WebSocket handshake");
      finish(answer.response);
      return;
    }
    write(answer.response);
    if (mState == State::Closed)
    {
      return;
    }
    mState = State::Open;
    keepAlive(); // Replaces the handshake deadline.
    if (!mOwner.claim(shared_from_this()))
    {
      logLine("refused a second client");
      finish(protocol::closeFrame(kCloseBusy));
    }
  }

  void readFrames()
  {
    while (mState == State::Open)
    {
      const auto message = mReader.next();
      if (!message)
      {
        if (mReader.error())
        {
          logLine("closed a client that broke the WebSocket protocol");
          finish(protocol::closeFrame(mReader.error()));
        }
        return;
      }
      switch (message->opcode)
      {
      case protocol::kText:
        if (protocol::isUtf8(message->payload))
        {
          mOwner.handle(*this, message->payload);
        }
        else
        {
          finish(protocol::closeFrame(1007));
        }
        break;
      case protocol::kPing:
        write(protocol::frame(protocol::kPong, message->payload));
        break;
      case protocol::kClose:
        finish(protocol::closeFrame(protocol::closeReply(message->payload)));
        break;
      default: // Binary messages and unsolicited pongs mean nothing here.
        break;
      }
    }
  }

  // Sends the last bytes, then gives the client a moment to hang up first.
  void finish(std::string last)
  {
    mState = State::Closing;
    mOwner.release(this);
    setDeadline(kClosingTimeout);
    write(std::move(last));
  }

  void write(std::string bytes)
  {
    mUnsentBytes += bytes.size();
    mUnsent.push_back(std::move(bytes));
    if (mUnsentBytes > kMaxUnsentBytes)
    {
      logLine("dropped a client that stopped reading");
      kill();
    }
    else if (mUnsent.size() == 1)
    {
      writeNext();
    }
  }

  void writeNext()
  {
    asio::async_write(mSocket,
                      asio::buffer(mUnsent.front()),
                      [self = shared_from_this()](std::error_code error, size_t size) {
                        if (self->mState == State::Closed)
                        {
                          return;
                        }
                        if (error)
                        {
                          self->kill();
                          return;
                        }
                        self->mUnsentBytes -= size;
                        self->mUnsent.pop_front();
                        if (!self->mUnsent.empty())
                        {
                          self->writeNext();
                        }
                        else if (self->mState == State::Closing)
                        {
                          std::error_code ignored;
                          self->mSocket.shutdown(tcp::socket::shutdown_send, ignored);
                        }
                      });
  }

  Owner& mOwner;
  tcp::socket mSocket;
  asio::steady_timer mDeadline;
  State mState = State::Handshake;
  int mSilentPings = 0; // Pings sent since the client was last heard from.
  std::array<char, 4096> mChunk;
  std::string mRequest;
  protocol::FrameReader mReader;
  std::deque<std::string> mUnsent; // The front one is being written.
  size_t mUnsentBytes = 0;
};

} // namespace

struct Server::Impl : Owner
{
  Impl(Options options, std::function<void(Status)> onStatus)
    : mOptions(std::move(options))
    , mOnStatus(std::move(onStatus))
    , mAcceptor(mIo)
    , mRetry(mIo)
    , mSignals(mIo, SIGINT, SIGTERM)
  {
  }

  std::error_code listen()
  {
    std::error_code error;
    const tcp::endpoint endpoint{asio::ip::address_v4::loopback(), mOptions.port};
    const auto failed = [&] {
      if (error)
      {
        logLine("cannot listen on 127.0.0.1:" + std::to_string(mOptions.port) + ": " + error.message());
      }
      return static_cast<bool>(error);
    };
    if (mAcceptor.open(endpoint.protocol(), error); failed())
    {
      return error;
    }
#ifdef _WIN32
    // SO_REUSEADDR on Windows would let two programs share the port.
    const BOOL exclusive = TRUE;
    const SOCKET native = mAcceptor.native_handle();
    ::setsockopt(native,
                 SOL_SOCKET,
                 SO_EXCLUSIVEADDRUSE,
                 reinterpret_cast<const char*>(&exclusive),
                 sizeof exclusive);
    // The browser that "Open PatternAgents" starts must not inherit the socket and keep the port.
    ::SetHandleInformation(reinterpret_cast<HANDLE>(native), HANDLE_FLAG_INHERIT, 0);
#else
    // Allows restarting while the previous run's connections are in TIME_WAIT.
    mAcceptor.set_option(tcp::acceptor::reuse_address(true), error);
#endif
    if (mAcceptor.bind(endpoint, error); failed())
    {
      return error;
    }
    if (mAcceptor.listen(asio::socket_base::max_listen_connections, error); failed())
    {
      return error;
    }
    logLine("listening on ws://127.0.0.1:" + std::to_string(mOptions.port)
            + (mOptions.offline ? " (offline, Link disabled)" : ""));
    accept();
    mSignals.async_wait([this](std::error_code waitError, int) {
      if (!waitError)
      {
        shutdown();
      }
    });
    return {};
  }

  void run()
  {
    for (;;)
    {
      try
      {
        mIo.run();
        return;
      }
      catch (const std::exception& exception) // Only Link and allocation can throw.
      {
        logLine(std::string("error: ") + exception.what());
        if (const auto active = mActive)
        {
          active->kill();
        }
      }
    }
  }

  void shutdown()
  {
    if (const auto active = mActive)
    {
      active->kill();
    }
    mIo.stop();
  }

  void accept()
  {
    mAcceptor.async_accept([this](std::error_code error, tcp::socket socket) {
      if (error == asio::error::operation_aborted)
      {
        return;
      }
      if (error) // Such as too many open files: do not spin.
      {
        mRetry.expires_after(std::chrono::milliseconds(200));
        mRetry.async_wait([this](std::error_code) { accept(); });
        return;
      }
      std::error_code ignored;
      socket.set_option(tcp::no_delay(true), ignored); // Replies are timing samples.
      std::make_shared<Connection>(*this, std::move(socket))->start();
      accept();
    });
  }

  const Options& options() const override { return mOptions; }

  bool claim(const std::shared_ptr<Connection>& connection) override
  {
    if (mActive)
    {
      return false;
    }
    mActive = connection;
    mLink.emplace(mOptions.offline, [this, weak = std::weak_ptr<Connection>(connection)] {
      asio::post(mIo, [this, weak] {
        const auto changed = weak.lock();
        if (changed && changed == mActive)
        {
          changed->sendText("{\"type\":\"changed\"}");
          report();
        }
      });
    });
    logLine("client connected");
    report();
    return true;
  }

  void release(const Connection* connection) override
  {
    if (mActive.get() != connection)
    {
      return;
    }
    mActive.reset();
    mLink.reset(); // Leaves the Link session without publishing a stop to the other peers.
    logLine("client disconnected");
    report();
  }

  void report()
  {
    if (mOnStatus)
    {
      mOnStatus({mActive != nullptr, mLink ? mLink->peers() : 0});
    }
  }

  void handle(Connection& connection, const std::string& text) override
  {
    const auto message = protocol::parseJsonObject(text);
    if (!message)
    {
      logLine("ignored a message that is not a JSON object");
      return;
    }
    // The member `name` if it has the right kind.
    const auto member = [&](const char* name, JsonValue::Kind kind) -> const JsonValue* {
      const auto found = message->find(name);
      return found != message->end() && found->second.kind == kind ? &found->second : nullptr;
    };
    const auto* typeMember = member("type", JsonValue::String);
    const std::string type = typeMember ? typeMember->text : "";
    const auto* id = member("id", JsonValue::Number);
    const auto* bpm = member("bpm", JsonValue::Number);
    const auto* enabled = member("enabled", JsonValue::Boolean);
    const auto* playing = member("playing", JsonValue::Boolean);

    if (type == "sample" && id)
    {
      connection.sendText(mLink->sample(id->text));
    }
    else if (type == "tempo" && bpm && bpm->number >= kMinBpm && bpm->number <= kMaxBpm)
    {
      mLink->setTempo(bpm->number);
    }
    else if (type == "sync" && enabled)
    {
      mLink->setSync(enabled->boolean);
    }
    else if (type == "playing" && playing)
    {
      if (!mLink->setPlaying(playing->boolean))
      {
        logLine("ignored 'playing': start/stop sync is off");
      }
    }
    else
    {
      logLine("ignored an unknown or invalid message");
    }
  }

  Options mOptions;
  std::function<void(Status)> mOnStatus;
  asio::io_context mIo{1}; // Before everything that uses it, so destroyed after.
  tcp::acceptor mAcceptor;
  asio::steady_timer mRetry;
  asio::signal_set mSignals;
  std::shared_ptr<Connection> mActive;
  std::optional<LinkClient> mLink; // Engaged exactly while mActive is set.
};

Server::Server(Options options, std::function<void(Status)> onStatus)
  : mImpl(std::make_unique<Impl>(std::move(options), std::move(onStatus)))
{
}

Server::~Server() = default;

std::error_code Server::listen()
{
  return mImpl->listen();
}

void Server::run()
{
  mImpl->run();
}

void Server::stop()
{
  asio::post(mImpl->mIo, [impl = mImpl.get()] { impl->shutdown(); });
}

Options parseOptions(int argc, const char* const* argv)
{
  Options options;
  const auto stop = [&options](int status, std::string message) {
    options.exitStatus = status;
    options.message = std::move(message);
    return options;
  };
  const std::string usage =
    "Usage: link-helper [--port N] [--allow-origin ORIGIN]... [--offline] [--no-notice]\n"
    "  --port N               Loopback port (default 20808)\n"
    "  --allow-origin ORIGIN  Also accept this exact origin, e.g. https://app.example.com\n"
    "  --offline              Serve the protocol without joining Link on the network\n"
    "  --no-notice            Desktop app: do not show the welcome message\n";

  for (int i = 1; i < argc; ++i)
  {
    const std::string argument = argv[i];
    if (argument == "--help")
    {
      return stop(EXIT_SUCCESS, usage);
    }
    if (argument == "--offline")
    {
      options.offline = true;
    }
    else if (argument == "--no-notice")
    {
      options.notice = false;
    }
    else if (argument == "--port" && i + 1 < argc)
    {
      char* end = nullptr;
      const long port = std::strtol(argv[++i], &end, 10);
      if (*end != '\0' || port < 1 || port > 65535)
      {
        return stop(EXIT_FAILURE, usage);
      }
      options.port = static_cast<uint16_t>(port);
    }
    else if (argument == "--allow-origin" && i + 1 < argc)
    {
      const std::string origin = protocol::lowercase(argv[++i]);
      if (!protocol::isOrigin(origin))
      {
        return stop(EXIT_FAILURE,
                    "Not an origin (expected scheme://host[:port]): " + std::string(argv[i]) + "\n");
      }
      options.allowedOrigins.insert(origin);
    }
    else
    {
      return stop(EXIT_FAILURE, usage);
    }
  }
  return options;
}

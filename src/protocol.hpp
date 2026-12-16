// The WebSocket and JSON subset the helper needs. Pure functions: no sockets, no Link.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace protocol
{

constexpr size_t kMaxMessageBytes = 4096;
constexpr size_t kMaxRequestBytes = 65536; // Generous: 127.0.0.1 cookies are shared by every port.

// Accepts exactly http(s)://host[:port] in lower case, which is what browsers send.
bool isOrigin(std::string_view origin);
bool isOriginAllowed(std::string origin, const std::set<std::string>& extra);
std::string lowercase(std::string text);

struct Handshake
{
  int status = 400; // 101 when this is a well-formed WebSocket request from an allowed origin.
  std::string origin; // For the log.
  std::string response; // Complete HTTP response to send.
};

// `request` is everything up to and including the blank line.
Handshake answerHandshake(std::string_view request, const std::set<std::string>& extraOrigins);
std::string httpError(int status);

enum Opcode : uint8_t
{
  kContinuation = 0x0,
  kText = 0x1,
  kBinary = 0x2,
  kClose = 0x8,
  kPing = 0x9,
  kPong = 0xA,
};

struct Message
{
  Opcode opcode;
  std::string payload;
};

// Reassembles client frames. Never holds more than one message plus what was appended last.
class FrameReader
{
public:
  void append(std::string_view bytes) { mBuffer.append(bytes); }

  // The next complete message or control frame. Empty: check error(), else more bytes are needed.
  std::optional<Message> next();

  // Close code for a protocol violation, or 0.
  int error() const { return mError; }

private:
  std::optional<Message> fail(int code);

  std::string mBuffer;
  std::optional<Message> mFragments; // A message whose final fragment has not arrived.
  int mError = 0;
};

std::string frame(Opcode opcode, std::string_view payload);
std::string closeFrame(int code);
// The code to answer a client's close frame with.
int closeReply(std::string_view payload);
bool isUtf8(std::string_view text);

struct JsonValue
{
  enum Kind
  {
    Other, // null, array or object: valid, but no message uses them.
    Boolean,
    Number,
    String,
  } kind = Other;
  bool boolean = false;
  double number = 0;
  std::string text; // A string's value, or a number exactly as it was written.
};
using JsonObject = std::map<std::string, JsonValue>;

// Empty unless `text` is one valid JSON object. Numbers too large for a double are invalid.
std::optional<JsonObject> parseJsonObject(std::string_view text);

} // namespace protocol

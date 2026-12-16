// SPDX-License-Identifier: GPL-2.0-or-later
#include "protocol.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace protocol
{
namespace
{

bool isDigit(char c)
{
  return c >= '0' && c <= '9';
}

bool isAlnum(char c)
{
  return isDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

std::string_view trim(std::string_view text)
{
  const auto first = text.find_first_not_of(" \t");
  if (first == std::string_view::npos)
  {
    return {};
  }
  return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

// Case-insensitive search of a comma-separated header value.
bool hasToken(const std::string& value, std::string_view token)
{
  const std::string list = lowercase(value);
  for (size_t start = 0; start <= list.size();)
  {
    const size_t end = std::min(list.find(',', start), list.size());
    if (trim(std::string_view(list).substr(start, end - start)) == token)
    {
      return true;
    }
    start = end + 1;
  }
  return false;
}

// SHA-1 is required by the WebSocket handshake. It is not used for security.
std::string sha1(std::string data)
{
  const uint64_t bits = uint64_t{data.size()} * 8;
  data += '\x80';
  data.append((120 - data.size() % 64) % 64, '\0');
  for (int shift = 56; shift >= 0; shift -= 8)
  {
    data += static_cast<char>(bits >> shift);
  }

  const auto rotate = [](uint32_t x, int n) { return (x << n) | (x >> (32 - n)); };
  std::array<uint32_t, 5> h{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  for (size_t block = 0; block < data.size(); block += 64)
  {
    std::array<uint32_t, 80> w{};
    for (size_t i = 0; i < 64; ++i)
    {
      w[i / 4] = (w[i / 4] << 8) | static_cast<uint8_t>(data[block + i]);
    }
    for (size_t i = 16; i < 80; ++i)
    {
      w[i] = rotate(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    auto [a, b, c, d, e] = h;
    for (size_t i = 0; i < 80; ++i)
    {
      const uint32_t f = i < 20   ? ((b & c) | (~b & d)) + 0x5A827999
                         : i < 40 ? (b ^ c ^ d) + 0x6ED9EBA1
                         : i < 60 ? ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDC
                                  : (b ^ c ^ d) + 0xCA62C1D6;
      const uint32_t next = rotate(a, 5) + f + e + w[i];
      e = d;
      d = c;
      c = rotate(b, 30);
      b = a;
      a = next;
    }
    h = {h[0] + a, h[1] + b, h[2] + c, h[3] + d, h[4] + e};
  }

  std::string digest;
  for (const uint32_t word : h)
  {
    for (int shift = 24; shift >= 0; shift -= 8)
    {
      digest += static_cast<char>(word >> shift);
    }
  }
  return digest;
}

std::string base64(const std::string& data)
{
  static const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < data.size(); i += 3)
  {
    uint32_t group = 0;
    for (size_t j = 0; j < 3; ++j)
    {
      group = (group << 8) | (i + j < data.size() ? static_cast<uint8_t>(data[i + j]) : 0u);
    }
    for (size_t j = 0; j < 4; ++j)
    {
      out += i + j <= data.size() ? alphabet[(group >> (18 - 6 * j)) & 63] : '=';
    }
  }
  return out;
}

// 16 bytes in base64.
bool isWebSocketKey(const std::string& key)
{
  return key.size() == 24 && key.compare(22, 2, "==") == 0
         && std::all_of(key.begin(), key.begin() + 22, [](char c) {
              return isAlnum(c) || c == '+' || c == '/';
            });
}

using Headers = std::map<std::string, std::vector<std::string>>; // Lower-case names.

// Empty if the request is not a well-formed HTTP/1.1 GET.
std::optional<Headers> parseRequest(std::string_view request)
{
  Headers headers;
  for (bool first = true;; first = false)
  {
    const size_t end = request.find("\r\n");
    if (end == std::string_view::npos)
    {
      return std::nullopt;
    }
    const std::string_view line = request.substr(0, end);
    request.remove_prefix(end + 2);
    // Covers NUL, stray CR or LF, and anything that could garble the log.
    if (std::any_of(line.begin(), line.end(), [](char c) {
          return (static_cast<uint8_t>(c) < 0x20 && c != '\t') || c == 0x7F;
        }))
    {
      return std::nullopt;
    }
    if (first)
    {
      constexpr std::string_view start = "GET /", finish = " HTTP/1.1";
      if (line.size() < start.size() + finish.size() || line.substr(0, start.size()) != start
          || line.substr(line.size() - finish.size()) != finish
          || line.find(' ', start.size()) != line.size() - finish.size())
      {
        return std::nullopt;
      }
      continue;
    }
    if (line.empty())
    {
      return headers;
    }
    const size_t colon = line.find(':');
    if (colon == 0 || colon == std::string_view::npos
        || !std::all_of(line.begin(), line.begin() + colon, [](char c) {
             return isAlnum(c) || std::strchr("!#$%&'*+-.^_`|~", c);
           }))
    {
      return std::nullopt; // Includes folded header lines, which start with a space.
    }
    headers[lowercase(std::string(line.substr(0, colon)))].emplace_back(
      trim(line.substr(colon + 1)));
  }
}

// Recursive descent over one JSON text. Only the top-level object's scalar members are kept.
class JsonParser
{
public:
  explicit JsonParser(std::string_view text)
    : mText(text)
  {
  }

  std::optional<JsonObject> parse()
  {
    JsonObject object;
    skipSpace();
    if (!members(object, 0))
    {
      return std::nullopt;
    }
    skipSpace();
    if (mPosition != mText.size())
    {
      return std::nullopt;
    }
    return object;
  }

private:
  static constexpr int kMaxDepth = 32;

  char peek() const { return mPosition < mText.size() ? mText[mPosition] : '\0'; }

  bool take(char c)
  {
    if (peek() != c)
    {
      return false;
    }
    ++mPosition;
    return true;
  }

  bool take(std::string_view word)
  {
    if (mText.substr(mPosition, word.size()) != word)
    {
      return false;
    }
    mPosition += word.size();
    return true;
  }

  void skipSpace()
  {
    while (take(' ') || take('\t') || take('\n') || take('\r'))
    {
    }
  }

  bool members(JsonObject& object, int depth)
  {
    if (depth > kMaxDepth || !take('{'))
    {
      return false;
    }
    skipSpace();
    if (take('}'))
    {
      return true;
    }
    do
    {
      std::string key;
      JsonValue item;
      skipSpace();
      if (!string(key))
      {
        return false;
      }
      skipSpace();
      if (!take(':') || !value(item, depth))
      {
        return false;
      }
      object[key] = std::move(item);
    } while (take(','));
    return take('}');
  }

  bool elements(int depth)
  {
    if (depth > kMaxDepth || !take('['))
    {
      return false;
    }
    skipSpace();
    if (take(']'))
    {
      return true;
    }
    do
    {
      JsonValue item;
      if (!value(item, depth))
      {
        return false;
      }
    } while (take(','));
    return take(']');
  }

  // Consumes surrounding space too.
  bool value(JsonValue& out, int depth)
  {
    skipSpace();
    bool valid = false;
    if (peek() == '{')
    {
      JsonObject nested;
      valid = members(nested, depth + 1);
    }
    else if (peek() == '[')
    {
      valid = elements(depth + 1);
    }
    else if (peek() == '"')
    {
      out.kind = JsonValue::String;
      valid = string(out.text);
    }
    else if (take("true") || take("false"))
    {
      out.kind = JsonValue::Boolean;
      out.boolean = mText[mPosition - 2] == 'u';
      valid = true;
    }
    else if (take("null"))
    {
      valid = true;
    }
    else
    {
      valid = number(out);
    }
    skipSpace();
    return valid;
  }

  bool digits()
  {
    const size_t start = mPosition;
    while (isDigit(peek()))
    {
      ++mPosition;
    }
    return mPosition > start;
  }

  bool number(JsonValue& out)
  {
    const size_t start = mPosition;
    take('-');
    if (!take('0') && !digits())
    {
      return false;
    }
    if (take('.') && !digits())
    {
      return false;
    }
    if (take('e') || take('E'))
    {
      take('+') || take('-');
      if (!digits())
      {
        return false;
      }
    }
    out.kind = JsonValue::Number;
    out.text = mText.substr(start, mPosition - start);
    out.number = std::strtod(out.text.c_str(), nullptr); // The locale is never changed from "C".
    return std::isfinite(out.number);
  }

  // Every key and value the protocol knows is ASCII, so other \u escapes only need to be valid.
  bool string(std::string& out)
  {
    if (!take('"'))
    {
      return false;
    }
    while (mPosition < mText.size())
    {
      const char c = mText[mPosition++];
      if (c == '"')
      {
        return true;
      }
      if (static_cast<uint8_t>(c) < 0x20)
      {
        return false;
      }
      if (c != '\\')
      {
        out += c;
        continue;
      }
      const char escape = peek();
      ++mPosition;
      static const std::string_view names = "\"\\/bfnrt", values = "\"\\/\b\f\n\r\t";
      if (const size_t index = names.find(escape); index != std::string_view::npos)
      {
        out += values[index];
        continue;
      }
      if (escape != 'u' || mText.size() - mPosition < 4)
      {
        return false;
      }
      unsigned code = 0;
      for (int i = 0; i < 4; ++i)
      {
        const char digit = mText[mPosition++];
        const char lower = static_cast<char>(digit | 0x20);
        if (!isDigit(digit) && (lower < 'a' || lower > 'f'))
        {
          return false;
        }
        code = code * 16 + static_cast<unsigned>(isDigit(digit) ? digit - '0' : lower - 'a' + 10);
      }
      out += code < 0x80 ? static_cast<char>(code) : '?';
    }
    return false;
  }

  std::string_view mText;
  size_t mPosition = 0;
};

} // namespace

std::string lowercase(std::string text)
{
  for (char& c : text)
  {
    if (c >= 'A' && c <= 'Z')
    {
      c = static_cast<char>(c + 32);
    }
  }
  return text;
}

bool isOrigin(std::string_view origin)
{
  const size_t scheme = origin.substr(0, 7) == "http://"    ? 7
                        : origin.substr(0, 8) == "https://" ? 8
                                                            : 0;
  if (!scheme)
  {
    return false;
  }
  origin.remove_prefix(scheme);
  std::string_view host = origin;
  if (const size_t colon = origin.rfind(':');
      colon != std::string_view::npos && origin.back() != ']')
  {
    host = origin.substr(0, colon);
    const std::string_view port = origin.substr(colon + 1);
    if (port.empty() || port.size() > 5 || !std::all_of(port.begin(), port.end(), isDigit))
    {
      return false;
    }
  }
  const bool ipv6 = host.size() > 2 && host.front() == '[' && host.back() == ']';
  if (ipv6)
  {
    host = host.substr(1, host.size() - 2);
  }
  return !host.empty() && std::all_of(host.begin(), host.end(), [ipv6](char c) {
    return isDigit(c) || (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.'
           || (ipv6 && c == ':');
  });
}

bool isOriginAllowed(std::string origin, const std::set<std::string>& extra)
{
  origin = lowercase(std::move(origin));
  if (!isOrigin(origin))
  {
    return false; // "null" or malformed.
  }
  if (origin == "https://www.halimbeere.com" || origin == "https://halimbeere.com"
      || extra.count(origin))
  {
    return true;
  }
  const size_t hostStart = origin.find("//") + 2;
  const std::string host = origin.substr(hostStart, origin.find(':', hostStart) - hostStart);
  return host == "localhost" || host == "127.0.0.1";
}

std::string httpError(int status)
{
  const char* reason = status == 403   ? "Forbidden"
                       : status == 426 ? "Upgrade Required"
                       : status == 431 ? "Request Header Fields Too Large"
                                       : "Bad Request";
  const std::string body = "This is the PatternAgents Link helper. Only PatternAgents can use it.\n";
  return "HTTP/1.1 " + std::to_string(status) + " " + reason
         + "\r\nConnection: close\r\nContent-Type: text/plain\r\n"
         + (status == 426 ? "Upgrade: websocket\r\nSec-WebSocket-Version: 13\r\n" : "")
         + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

Handshake answerHandshake(std::string_view request, const std::set<std::string>& extraOrigins)
{
  Handshake result;
  const auto headers = parseRequest(request);
  // The value of a header that must appear exactly once, else empty.
  const auto only = [&](const char* name) -> std::string {
    const auto found = headers->find(name);
    return found != headers->end() && found->second.size() == 1 ? found->second.front() : "";
  };
  const auto anyHasToken = [&](const char* name, const char* token) {
    const auto found = headers->find(name);
    return found != headers->end()
           && std::any_of(found->second.begin(), found->second.end(), [&](const std::string& value) {
                return hasToken(value, token);
              });
  };

  if (!headers || only("host").empty())
  {
    result.status = 400;
  }
  else if (result.origin = only("origin"); !isOriginAllowed(result.origin, extraOrigins))
  {
    result.status = 403;
  }
  else if (!anyHasToken("upgrade", "websocket") || !anyHasToken("connection", "upgrade")
           || only("sec-websocket-version") != "13")
  {
    result.status = 426;
  }
  else if (const std::string key = only("sec-websocket-key"); isWebSocketKey(key))
  {
    result.status = 101;
    result.response = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                      "Connection: Upgrade\r\nSec-WebSocket-Accept: "
                      + base64(sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11")) + "\r\n\r\n";
    return result;
  }
  result.response = httpError(result.status);
  return result;
}

std::optional<Message> FrameReader::fail(int code)
{
  mError = code;
  return std::nullopt;
}

std::optional<Message> FrameReader::next()
{
  const auto byte = [this](size_t i) { return static_cast<uint8_t>(mBuffer[i]); };
  while (!mError && mBuffer.size() >= 2)
  {
    const bool final = byte(0) & 0x80;
    const auto opcode = static_cast<Opcode>(byte(0) & 0x0F);
    const bool control = opcode & 0x8;
    uint64_t length = byte(1) & 0x7F;
    if ((byte(0) & 0x70) || !(byte(1) & 0x80) || (control && (!final || length > 125)))
    {
      return fail(1002); // Extensions were not negotiated; clients must mask; RFC 6455 5.5.
    }
    if (control ? opcode > kPong : opcode > kBinary)
    {
      return fail(1002);
    }
    if (!control && (opcode == kContinuation) != mFragments.has_value())
    {
      return fail(1002);
    }

    const size_t lengthBytes = length == 126 ? 2 : length == 127 ? 8 : 0;
    if (mBuffer.size() < 2 + lengthBytes)
    {
      return std::nullopt;
    }
    if (lengthBytes)
    {
      length = 0;
      for (size_t i = 0; i < lengthBytes; ++i)
      {
        length = (length << 8) | byte(2 + i);
      }
      if (length < (lengthBytes == 2 ? 126u : 65536u) || (length >> 63))
      {
        return fail(1002); // Lengths must use the shortest form.
      }
    }
    // Judged from the header alone, before any of the payload is kept.
    const size_t already = !control && mFragments ? mFragments->payload.size() : 0;
    if (length > kMaxMessageBytes - already)
    {
      return fail(1009);
    }

    const size_t maskAt = 2 + lengthBytes, payloadAt = maskAt + 4;
    const size_t size = static_cast<size_t>(length);
    if (mBuffer.size() < payloadAt + size)
    {
      return std::nullopt;
    }
    std::string payload = mBuffer.substr(payloadAt, size);
    for (size_t i = 0; i < size; ++i)
    {
      payload[i] = static_cast<char>(payload[i] ^ mBuffer[maskAt + i % 4]);
    }
    mBuffer.erase(0, payloadAt + size);

    if (control)
    {
      return Message{opcode, std::move(payload)}; // May arrive between fragments.
    }
    if (opcode == kContinuation)
    {
      mFragments->payload += payload;
    }
    else
    {
      mFragments = Message{opcode, std::move(payload)};
    }
    if (final)
    {
      auto message = std::move(mFragments);
      mFragments.reset();
      return message;
    }
  }
  return std::nullopt;
}

std::string frame(Opcode opcode, std::string_view payload)
{
  std::string out{static_cast<char>(0x80 | opcode)};
  if (payload.size() < 126)
  {
    out += static_cast<char>(payload.size());
  }
  else // Everything sent is below 64 KiB: replies echo at most one kMaxMessageBytes message.
  {
    out += static_cast<char>(126);
    out += static_cast<char>(payload.size() >> 8);
    out += static_cast<char>(payload.size());
  }
  return out.append(payload);
}

std::string closeFrame(int code)
{
  const char payload[] = {static_cast<char>(code >> 8), static_cast<char>(code)};
  return frame(kClose, {payload, sizeof payload});
}

int closeReply(std::string_view payload)
{
  if (payload.empty())
  {
    return 1000;
  }
  if (payload.size() == 1)
  {
    return 1002;
  }
  const int code = static_cast<uint8_t>(payload[0]) << 8 | static_cast<uint8_t>(payload[1]);
  const bool valid = (code >= 1000 && code <= 1014 && (code < 1004 || code > 1006))
                     || (code >= 3000 && code <= 4999);
  return valid ? code : 1002;
}

bool isUtf8(std::string_view text)
{
  for (size_t i = 0; i < text.size();)
  {
    const uint8_t lead = static_cast<uint8_t>(text[i++]);
    const int extra = lead < 0x80                    ? 0
                      : lead >= 0xC2 && lead <= 0xDF ? 1
                      : (lead & 0xF0) == 0xE0        ? 2
                      : lead >= 0xF0 && lead <= 0xF4 ? 3
                                                     : -1;
    if (extra < 0 || text.size() - i < static_cast<size_t>(extra))
    {
      return false;
    }
    uint32_t code = extra == 1 ? lead & 0x1F : extra == 2 ? lead & 0x0F : lead & 0x07;
    for (int j = 0; j < extra; ++j)
    {
      const uint8_t next = static_cast<uint8_t>(text[i++]);
      if ((next & 0xC0) != 0x80)
      {
        return false;
      }
      code = (code << 6) | (next & 0x3F);
    }
    if ((extra == 2 && (code < 0x800 || (code >= 0xD800 && code <= 0xDFFF)))
        || (extra == 3 && (code < 0x10000 || code > 0x10FFFF)))
    {
      return false;
    }
  }
  return true;
}

std::optional<JsonObject> parseJsonObject(std::string_view text)
{
  return JsonParser(text).parse();
}

} // namespace protocol

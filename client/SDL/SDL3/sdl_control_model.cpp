/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the control door's words (/control): commands in, replies out, one JSON line each
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <algorithm>
#include <cctype>
#include <cstring>

#include "sdl_control_model.hpp"
#include "sdl_stats_json.hpp"

namespace sdl::control
{
	namespace
	{
		/* Just enough JSON for one command: an object of strings, numbers, true, false, null and
		 * lists of strings. WinPR's JSON is not in every build, and a command needs no more. */
		class Reader
		{
		  public:
			explicit Reader(const std::string& text) : _s(text)
			{
			}

			void blanks()
			{
				while ((_i < _s.size()) && std::isspace(static_cast<unsigned char>(_s[_i])))
					_i++;
			}

			bool take(char c)
			{
				blanks();
				if ((_i < _s.size()) && (_s[_i] == c))
				{
					_i++;
					return true;
				}
				return false;
			}

			bool atEnd()
			{
				blanks();
				return _i >= _s.size();
			}

			[[nodiscard]] char peek()
			{
				blanks();
				return (_i < _s.size()) ? _s[_i] : '\0';
			}

			/* a JSON string (after blanks), unescaped to UTF-8 */
			bool string(std::string& out)
			{
				if (!take('"'))
					return false;
				out.clear();
				while (_i < _s.size())
				{
					const char c = _s[_i++];
					if (c == '"')
						return true;
					if (static_cast<unsigned char>(c) < 0x20)
						return false;
					if (c != '\\')
					{
						out += c;
						continue;
					}
					if (_i >= _s.size())
						return false;
					const char e = _s[_i++];
					switch (e)
					{
						case '"':
						case '\\':
						case '/':
							out += e;
							break;
						case 'b':
							out += '\b';
							break;
						case 'f':
							out += '\f';
							break;
						case 'n':
							out += '\n';
							break;
						case 'r':
							out += '\r';
							break;
						case 't':
							out += '\t';
							break;
						case 'u':
						{
							uint32_t cp = 0;
							if (!hex4(cp))
								return false;
							if ((cp >= 0xD800) && (cp <= 0xDBFF))
							{
								uint32_t low = 0;
								if (((_i + 1) >= _s.size()) || (_s[_i] != '\\') ||
								    (_s[_i + 1] != 'u'))
									return false;
								_i += 2;
								if (!hex4(low) || (low < 0xDC00) || (low > 0xDFFF))
									return false;
								cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
							}
							else if ((cp >= 0xDC00) && (cp <= 0xDFFF))
								return false;
							utf8(cp, out);
						}
						break;
						default:
							return false;
					}
				}
				return false;
			}

			/* a JSON number as its text (after blanks) */
			bool number(std::string& out)
			{
				blanks();
				const size_t start = _i;
				if ((_i < _s.size()) && (_s[_i] == '-'))
					_i++;
				const size_t digits = _i;
				while ((_i < _s.size()) && std::isdigit(static_cast<unsigned char>(_s[_i])))
					_i++;
				if (_i == digits)
					return false;
				if ((_i < _s.size()) && (_s[_i] == '.'))
				{
					_i++;
					const size_t fraction = _i;
					while ((_i < _s.size()) && std::isdigit(static_cast<unsigned char>(_s[_i])))
						_i++;
					if (_i == fraction)
						return false;
				}
				if ((_i < _s.size()) && ((_s[_i] == 'e') || (_s[_i] == 'E')))
				{
					_i++;
					if ((_i < _s.size()) && ((_s[_i] == '+') || (_s[_i] == '-')))
						_i++;
					const size_t exponent = _i;
					while ((_i < _s.size()) && std::isdigit(static_cast<unsigned char>(_s[_i])))
						_i++;
					if (_i == exponent)
						return false;
				}
				out = _s.substr(start, _i - start);
				return true;
			}

			bool word(const char* w)
			{
				blanks();
				const size_t n = strlen(w);
				if (_s.compare(_i, n, w) != 0)
					return false;
				_i += n;
				return true;
			}

		  private:
			bool hex4(uint32_t& v)
			{
				if ((_i + 4) > _s.size())
					return false;
				v = 0;
				for (size_t k = 0; k < 4; k++)
				{
					const char c = _s[_i++];
					v <<= 4;
					if ((c >= '0') && (c <= '9'))
						v |= static_cast<uint32_t>(c - '0');
					else if ((c >= 'a') && (c <= 'f'))
						v |= static_cast<uint32_t>(c - 'a' + 10);
					else if ((c >= 'A') && (c <= 'F'))
						v |= static_cast<uint32_t>(c - 'A' + 10);
					else
						return false;
				}
				return true;
			}

			static void utf8(uint32_t cp, std::string& out)
			{
				if (cp < 0x80)
					out += static_cast<char>(cp);
				else if (cp < 0x800)
				{
					out += static_cast<char>(0xC0 | (cp >> 6));
					out += static_cast<char>(0x80 | (cp & 0x3F));
				}
				else if (cp < 0x10000)
				{
					out += static_cast<char>(0xE0 | (cp >> 12));
					out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
					out += static_cast<char>(0x80 | (cp & 0x3F));
				}
				else
				{
					out += static_cast<char>(0xF0 | (cp >> 18));
					out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
					out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
					out += static_cast<char>(0x80 | (cp & 0x3F));
				}
			}

			const std::string& _s;
			size_t _i = 0;
		};

		/* skip one value of any kind the reader knows; false on anything else */
		bool skipValue(Reader& r)
		{
			std::string ignored;
			switch (r.peek())
			{
				case '"':
					return r.string(ignored);
				case 't':
					return r.word("true");
				case 'f':
					return r.word("false");
				case 'n':
					return r.word("null");
				case '[':
				{
					r.take('[');
					if (r.take(']'))
						return true;
					do
					{
						if (!skipValue(r))
							return false;
					} while (r.take(','));
					return r.take(']');
				}
				default:
					return r.number(ignored);
			}
		}

		std::string lower(std::string s)
		{
			std::transform(s.begin(), s.end(), s.begin(),
			               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}

		std::optional<Command> parseJson(const std::string& line, std::string& id,
		                                 std::string& error)
		{
			Reader r(line);
			Command command;
			if (!r.take('{'))
			{
				error = "a command is a JSON object or a line of text";
				return std::nullopt;
			}
			if (!r.take('}'))
			{
				do
				{
					std::string key;
					if (!r.string(key) || !r.take(':'))
					{
						error = "not JSON: a key and a colon were expected";
						return std::nullopt;
					}
					if (key == "id")
					{
						std::string text;
						if (r.peek() == '"')
						{
							if (!r.string(text))
							{
								error = "not JSON: a bad id";
								return std::nullopt;
							}
							command.id = quote(text);
						}
						else if (r.number(text))
							command.id = text;
						else
						{
							error = "the id must be a number or a string";
							return std::nullopt;
						}
						id = command.id;
					}
					else if (key == "cmd")
					{
						if (!r.string(command.name))
						{
							error = "\"cmd\" must be a string";
							return std::nullopt;
						}
					}
					else if (key == "args")
					{
						if (r.peek() == '"')
						{
							std::string text;
							if (!r.string(text))
							{
								error = "not JSON: a bad \"args\" string";
								return std::nullopt;
							}
							auto split = splitArgs(text, error);
							if (!split)
								return std::nullopt;
							command.args = std::move(*split);
						}
						else if (r.take('['))
						{
							if (!r.take(']'))
							{
								do
								{
									std::string arg;
									if (!r.string(arg))
									{
										error = "\"args\" must be a list of strings";
										return std::nullopt;
									}
									command.args.push_back(std::move(arg));
								} while (r.take(','));
								if (!r.take(']'))
								{
									error = "not JSON: the \"args\" list is not closed";
									return std::nullopt;
								}
							}
						}
						else
						{
							error = "\"args\" must be a list of strings or a string";
							return std::nullopt;
						}
					}
					else if (!skipValue(r))
					{
						error = "not JSON: a value of \"" + key + "\" could not be read";
						return std::nullopt;
					}
				} while (r.take(','));
				if (!r.take('}'))
				{
					error = "not JSON: the object is not closed";
					return std::nullopt;
				}
			}
			if (!r.atEnd())
			{
				error = "not JSON: text after the object";
				return std::nullopt;
			}
			if (command.name.empty())
			{
				error = "no \"cmd\"";
				return std::nullopt;
			}
			command.name = lower(command.name);
			return command;
		}

		bool hasPrefix(const std::string& s, const char* prefix)
		{
			return s.rfind(prefix, 0) == 0;
		}
	} // namespace

	std::optional<std::vector<std::string>> splitArgs(const std::string& text, std::string& error)
	{
		std::vector<std::string> args;
		std::string cur;
		bool inArg = false;
		char quoteChar = '\0';
		for (size_t i = 0; i < text.size(); i++)
		{
			const char c = text[i];
			if (quoteChar == '\'')
			{
				if (c == '\'')
					quoteChar = '\0';
				else
					cur += c;
				continue;
			}
			if (quoteChar == '"')
			{
				if (c == '"')
					quoteChar = '\0';
				else if ((c == '\\') && ((i + 1) < text.size()))
					cur += text[++i];
				else
					cur += c;
				continue;
			}
			if (std::isspace(static_cast<unsigned char>(c)))
			{
				if (inArg)
					args.push_back(std::move(cur));
				cur.clear();
				inArg = false;
				continue;
			}
			inArg = true;
			if ((c == '"') || (c == '\''))
				quoteChar = c;
			else if ((c == '\\') && ((i + 1) < text.size()))
				cur += text[++i];
			else
				cur += c;
		}
		if (quoteChar != '\0')
		{
			error = std::string("a quote (") + quoteChar + ") is not closed";
			return std::nullopt;
		}
		if (inArg)
			args.push_back(std::move(cur));
		return args;
	}

	std::optional<Command> parse(const std::string& line, std::string& id, std::string& error)
	{
		id = "null";
		if (line.size() > maxLine)
		{
			error = "the line is longer than " + std::to_string(maxLine) + " bytes";
			return std::nullopt;
		}
		std::string text = line;
		if (!text.empty() && (text.back() == '\r'))
			text.pop_back();
		const auto first = text.find_first_not_of(" \t");
		if (first == std::string::npos)
		{
			error = "an empty line";
			return std::nullopt;
		}
		if (text[first] == '{')
		{
			auto command = parseJson(text, id, error);
			if (command && command->id.empty())
				command->id = "null";
			return command;
		}

		/* text: the first word is the command, the rest its arguments */
		auto words = splitArgs(text, error);
		if (!words)
			return std::nullopt;
		if (words->empty())
		{
			error = "an empty line";
			return std::nullopt;
		}
		Command command;
		command.id = "null";
		command.name = lower(words->front());
		command.args.assign(words->begin() + 1, words->end());
		return command;
	}

	const char* phaseName(Phase phase)
	{
		switch (phase)
		{
			case Phase::Idle:
				return "idle";
			case Phase::Connecting:
				return "connecting";
			case Phase::Connected:
				return "connected";
			case Phase::Ended:
				return "ended";
			default:
				return "unknown";
		}
	}

	std::string quote(const std::string& s)
	{
		return sdl::stats::quote(s);
	}

	std::string okReply(const std::string& id, const std::string& cmd, const std::string& fields)
	{
		std::string out = "{\"id\":" + (id.empty() ? std::string("null") : id) +
		                  ",\"ok\":true,\"cmd\":" + quote(cmd);
		if (!fields.empty())
			out += "," + fields;
		out += "}";
		return out;
	}

	std::string errorReply(const std::string& id, const std::string& cmd, const std::string& error)
	{
		return "{\"id\":" + (id.empty() ? std::string("null") : id) +
		       ",\"ok\":false,\"cmd\":" + quote(cmd) + ",\"error\":" + quote(error) + "}";
	}

	std::string stateFields(const State& state)
	{
		std::string out = "\"state\":" + quote(phaseName(state.phase)) +
		                  ",\"session\":" + std::to_string(state.session) +
		                  ",\"seconds\":" + std::to_string(state.seconds);
		if (state.phase != Phase::Idle)
		{
			out += ",\"host\":" + quote(state.host) + ",\"port\":" + std::to_string(state.port);
			out += ",\"transport\":" +
			       (state.transport.empty() ? std::string("null") : quote(state.transport));
			out += ",\"stats_lines\":" + std::to_string(state.statsLines);
		}
		if (state.phase == Phase::Ended)
			out += ",\"exit_code\":" + std::to_string(state.exitCode) +
			       ",\"exit_tag\":" + quote(state.exitTag) + ",\"reason\":" + quote(state.reason);
		return out;
	}

	std::string codecFields(const std::vector<std::string>& devices,
	                        const std::vector<CodecDecoders>& codecs)
	{
		std::string out = "\"devices\":[";
		for (size_t x = 0; x < devices.size(); x++)
			out += (x ? "," : "") + quote(devices[x]);
		out += "],\"codecs\":[";
		for (size_t x = 0; x < codecs.size(); x++)
		{
			const auto& c = codecs[x];
			out += std::string(x ? "," : "") + "{\"title\":" + quote(c.title) +
			       ",\"codec\":" + quote(c.codec) +
			       ",\"chroma\":" + quote(c.chroma == 444 ? "4:4:4" : "4:2:0") +
			       ",\"depth\":" + std::to_string(c.depth) + ",\"decoders\":[";
			for (size_t y = 0; y < c.decoders.size(); y++)
			{
				const auto& d = c.decoders[y];
				out += std::string(y ? "," : "") + "{\"name\":" + quote(d.name) +
				       ",\"hardware\":" + (d.hardware ? "true" : "false") +
				       ",\"takes\":" + (d.takes ? "true" : "false") + ",\"text\":" + quote(d.text) +
				       "}";
			}
			out += "]}";
		}
		out += "]";
		return out;
	}

	const std::vector<std::string>& commandNames()
	{
		static const std::vector<std::string> names = { "codecs",     "state", "stats", "connect",
			                                            "disconnect", "quit",  "help" };
		return names;
	}

	std::string hello(uint64_t pid, const std::string& door)
	{
		std::string out = "{\"event\":\"hello\",\"schema\":" + quote(schemaName) +
		                  ",\"version\":" + std::to_string(schemaVersion) +
		                  ",\"pid\":" + std::to_string(pid) + ",\"door\":" + quote(door) +
		                  ",\"commands\":[";
		const auto& names = commandNames();
		for (size_t x = 0; x < names.size(); x++)
			out += (x ? "," : "") + quote(names[x]);
		out += "]}";
		return out;
	}

	Door findDoor(int argc, const char* const* argv, std::vector<std::string>& rest)
	{
		Door door;
		rest.clear();
		for (int x = 1; x < argc; x++)
		{
			const std::string arg = argv[x] ? argv[x] : "";
			std::string value;
			bool match = false;
			for (const char* prefix : { "/control", "-control", "--control" })
			{
				if (arg == prefix)
					match = true;
				else if (hasPrefix(arg, prefix) && (arg.size() > strlen(prefix)) &&
				         (arg[strlen(prefix)] == ':'))
				{
					match = true;
					value = arg.substr(strlen(prefix) + 1);
				}
				if (match)
					break;
			}
			if (!match)
			{
				rest.push_back(arg);
				continue;
			}
			door.on = true;
			door.stdio = (value == "stdio");
			door.path = door.stdio ? std::string() : value;
		}
		return door;
	}

	bool namesHost(const std::string& arg)
	{
		for (const char* prefix : { "/v:", "-v:", "--v:" })
		{
			if (hasPrefix(arg, prefix))
				return true;
		}
		/* a connection file: FreeRDP takes an argument ending so as one */
		const auto dot = arg.find_last_of('.');
		if (dot != std::string::npos)
		{
			const auto ext = lower(arg.substr(dot));
			if ((ext == ".rdp") || (ext == ".rdpw"))
				return true;
		}
		return false;
	}
} // namespace sdl::control

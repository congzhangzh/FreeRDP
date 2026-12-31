/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The codec part of the panel: what both ends can, and what became of a choice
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

#include "sdl_codec_model.hpp"

#include <algorithm>
#include <array>
#include <sstream>
#include <utility>

namespace sdl::codec
{
	namespace
	{
		std::string filled(const char* english, const char* second, const Form& first,
		                   const Form& other, shell::Lang lang)
		{
			auto text = panel::panelWord(english, lang);
			for (const auto& [mark, form] :
			     { std::make_pair(std::string("{form}"), first), { second, other } })
			{
				const auto at = text.find(mark);
				if (at != std::string::npos)
					text.replace(at, mark.size(), panel::formText(form, lang));
			}
			return text;
		}
	} // namespace

	Form formOf(const std::string& codec, uint32_t chroma, uint32_t depth)
	{
		constexpr std::array<const char*, 4> names = { "H.264", "HEVC", "AV1", "AV2" };
		const auto it = std::find(names.begin(), names.end(), codec);
		if (it == names.end())
			return {};
		return { static_cast<uint32_t>(it - names.begin()) + 1, chroma, depth };
	}

	std::vector<Form> both(const std::vector<overlay::Ability>& server,
	                       const std::vector<overlay::Ability>& client)
	{
		std::vector<Form> forms;
		for (const auto& ability : server)
		{
			const auto form = formOf(ability.codec, ability.chroma, ability.depth);
			if ((form.codec != 0) && !ability.off && overlay::canDo(ability) &&
			    overlay::canDecode(client, ability) &&
			    (std::find(forms.begin(), forms.end(), form) == forms.end()))
				forms.push_back(form);
		}
		return forms;
	}

	std::string inUseText(const InUse& now, shell::Lang lang)
	{
		if (now.form.codec == 0)
			return "";
		auto text = panel::formText(now.form, lang);
		for (const auto& [word, hardware] :
		     { std::make_pair("there", now.there), std::make_pair("here", now.here) })
		{
			if ((hardware != 1) && (hardware != 2))
				continue;
			const bool wide = (lang == shell::Lang::Zh) || (lang == shell::Lang::Ja);
			text += " \xC2\xB7 " + panel::panelWord(word, lang) +
			        (wide ? "：" : ((lang == shell::Lang::Fr) ? " : " : ": ")) +
			        panel::panelWord((hardware == 2) ? "graphics card" : "processor", lang);
		}
		return text;
	}

	void Keeper::chose(panel::Action row)
	{
		_row = row;
	}

	void Keeper::answered(uint32_t answers, bool done)
	{
		if (answers == _answers)
			return;
		_answers = answers;
		const auto row = std::exchange(_row, panel::Action::None);
		if (!done)
			return;
		_codec = _codec || (row == panel::Action::Codec);
		_colour = _colour || (row == panel::Action::Colour);
		_depth = _depth || (row == panel::Action::Depth);
	}

	bool Keeper::any() const
	{
		return _codec || _colour || _depth;
	}

	std::string Keeper::ask(const Form& form, uint64_t now)
	{
		_number++;
		_askedAt = now;
		const auto codec = panel::formText({ form.codec, 0, 0 }, shell::Lang::En);
		return "codec keep " + std::to_string(_number) + ": " + (_codec ? codec : "-") + " " +
		       (_colour ? std::to_string(form.chroma) : "-") + " " +
		       (_depth ? std::to_string(form.depth) : "-");
	}

	bool Keeper::waiting() const
	{
		return _askedAt.has_value();
	}

	std::optional<bool> Keeper::look(const std::string& file, uint64_t now)
	{
		if (!_askedAt)
			return std::nullopt;
		std::istringstream text(file);
		uint32_t number = 0;
		std::string word;
		std::optional<bool> kept;
		if ((text >> number >> word) && (number == _number) &&
		    ((word == "kept") || (word == "failed")))
			kept = word == "kept";
		else if (now >= *_askedAt + waitMs)
			kept = false;
		if (kept)
			_askedAt.reset();
		return kept;
	}

	std::string Watch::look(const Now& now, shell::Lang lang)
	{
		const bool known = now.sent.codec != 0;
		const bool fits = known && now.chosen.takes(now.sent);
		std::string line;
		if (now.answers != _answers)
		{
			_answers = now.answers;
			_met = fits;
			_left = false;
			if (!now.done)
				line = filled("The server can't send {form}. Still {old}.", "{old}", now.wished,
				              known ? now.sent : now.chosen, lang);
		}
		else if (!now.waiting && known)
		{
			if (fits)
			{
				_met = true;
				_left = false;
			}
			else if (_met)
			{
				_met = false;
				_left = true;
				line = filled("The server stopped sending {form}. Now {new}.", "{new}", now.chosen,
				              now.sent, lang);
			}
		}
		_shown = now.waiting ? now.wished : (_left ? now.sent : now.chosen);
		return line;
	}

	const Form& Watch::shown() const
	{
		return _shown;
	}
} // namespace sdl::codec

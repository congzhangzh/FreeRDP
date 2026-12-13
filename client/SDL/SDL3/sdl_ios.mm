/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the iPhone and iPad keyboard
 *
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

#include "sdl_ios.hpp"

#import <UIKit/UIKit.h>

/* SDL has no text input property for these: its text field is found in its own view and
 * changed after SDL_StartTextInputWithProperties (which sets the field's traits each time) */
static UITextField *sdlTextField(UIView *view)
{
	if ([view isKindOfClass:[UITextField class]])
		return static_cast<UITextField *>(view);
	for (UIView *sub in view.subviews)
	{
		UITextField *field = sdlTextField(sub);
		if (field)
			return field;
	}
	return nil;
}

std::string sdl::ios::rawKeyboard(SDL_Window *window)
{
	if (!window)
		return {};
	auto *uiwindow = (__bridge UIWindow *)SDL_GetPointerProperty(
	    SDL_GetWindowProperties(window), SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, nullptr);
	if (!uiwindow)
		return {};
	UITextField *field = sdlTextField(uiwindow.rootViewController.view);
	if (!field)
		return {};
	field.keyboardType = UIKeyboardTypeASCIICapable;
	field.autocapitalizationType = UITextAutocapitalizationTypeNone;
	field.autocorrectionType = UITextAutocorrectionTypeNo;
	field.spellCheckingType = UITextSpellCheckingTypeNo;
	field.smartQuotesType = UITextSmartQuotesTypeNo;
	field.smartDashesType = UITextSmartDashesTypeNo;
	field.smartInsertDeleteType = UITextSmartInsertDeleteTypeNo;
	if (@available(iOS 17.0, *))
		field.inlinePredictionType = UITextInlinePredictionTypeNo;
	if ([field isFirstResponder])
		[field reloadInputViews];
	NSString *language = field.textInputMode.primaryLanguage;
	return language ? std::string([language UTF8String]) : std::string("?");
}

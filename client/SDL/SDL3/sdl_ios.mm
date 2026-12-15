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

#include <cmath>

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

/* white on clear, w x h pixels, drawn by UIKit: SDL wants straight alpha, Core Graphics gives the
 * colour multiplied by it, and white is white */
static SDL_Surface *picture(CGSize size, void (^draw)(void))
{
	const auto w = static_cast<int>(std::ceil(size.width));
	const auto h = static_cast<int>(std::ceil(size.height));
	if ((w <= 0) || (h <= 0))
		return nullptr;
	SDL_Surface *surface = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32);
	if (!surface)
		return nullptr;
	SDL_memset(surface->pixels, 0, static_cast<size_t>(surface->pitch) * h);
	CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
	CGContextRef context = CGBitmapContextCreate(
	    surface->pixels, w, h, 8, surface->pitch, space,
	    static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) | kCGBitmapByteOrder32Big);
	CGColorSpaceRelease(space);
	if (!context)
	{
		SDL_DestroySurface(surface);
		return nullptr;
	}
	/* UIKit counts from the top */
	CGContextTranslateCTM(context, 0, h);
	CGContextScaleCTM(context, 1, -1);
	UIGraphicsPushContext(context);
	draw();
	UIGraphicsPopContext();
	CGContextRelease(context);
	for (int y = 0; y < h; y++)
	{
		auto *pixel = static_cast<uint8_t *>(surface->pixels) + (static_cast<size_t>(y) * surface->pitch);
		for (int x = 0; x < w; x++, pixel += 4)
			pixel[0] = pixel[1] = pixel[2] = 0xFF;
	}
	return surface;
}

static NSAttributedString *line(const std::string &text, float pixels)
{
	NSString *string = [NSString stringWithUTF8String:text.c_str()];
	if (!string)
		return nil;
	return [[NSAttributedString alloc]
	    initWithString:string
	        attributes:@{
		        NSFontAttributeName : [UIFont systemFontOfSize:pixels weight:UIFontWeightMedium],
		        NSForegroundColorAttributeName : UIColor.whiteColor
	        }];
}

SDL_Surface *sdl::ios::textPicture(const std::string &text, float pixels)
{
	@autoreleasepool
	{
		NSAttributedString *string = line(text, pixels);
		if (!string)
			return nullptr;
		return picture(string.size, ^{
		  [string drawAtPoint:CGPointZero];
		});
	}
}

float sdl::ios::textWidth(const std::string &text, float pixels)
{
	@autoreleasepool
	{
		NSAttributedString *string = line(text, pixels);
		return string ? static_cast<float>(std::ceil(string.size.width)) : 0.0F;
	}
}

SDL_Surface *sdl::ios::symbolPicture(const std::string &name, float pixels)
{
	@autoreleasepool
	{
		UIImageSymbolConfiguration *how =
		    [UIImageSymbolConfiguration configurationWithPointSize:pixels
		                                                    weight:UIImageSymbolWeightRegular
		                                                     scale:UIImageSymbolScaleMedium];
		UIImage *image = [UIImage systemImageNamed:[NSString stringWithUTF8String:name.c_str()]
		                         withConfiguration:how];
		image = [image imageWithTintColor:UIColor.whiteColor
		                    renderingMode:UIImageRenderingModeAlwaysOriginal];
		if (!image)
			return nullptr;
		return picture(image.size, ^{
		  [image drawInRect:CGRectMake(0, 0, image.size.width, image.size.height)];
		});
	}
}

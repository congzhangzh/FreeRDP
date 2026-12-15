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
#include "sdl_key_row.hpp"
#include "sdl_utils.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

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

/* the row of keys above the on-screen keyboard: as wide as that one's own keys, the rest is
 * reached by sliding the row sideways */
@interface FRDPKeyRow : UIInputView
- (void)showLit:(uint32_t)lit;
@end

@implementation FRDPKeyRow
{
	UIScrollView *_scroll;
	NSMutableArray<UIButton *> *_buttons;
}

static constexpr CGFloat rowHeight = 46.0;
static constexpr CGFloat rowGap = 6.0;

static UIColor *keyColor(bool lit)
{
	if (lit)
		return [UIColor systemBlueColor];
	return [UIColor colorWithDynamicProvider:^UIColor *(UITraitCollection *traits) {
		return (traits.userInterfaceStyle == UIUserInterfaceStyleDark)
		           ? [UIColor colorWithWhite:1.0 alpha:0.3]
		           : [UIColor whiteColor];
	}];
}

- (instancetype)init
{
	self = [super initWithFrame:CGRectMake(0, 0, 320, rowHeight)
	             inputViewStyle:UIInputViewStyleKeyboard];
	if (!self)
		return nil;
	self.autoresizingMask = UIViewAutoresizingFlexibleWidth;
	/* iOS draws nothing behind the row: white keys on a light desktop were hard to see */
	self.backgroundColor = [UIColor colorWithDynamicProvider:^UIColor *(UITraitCollection *traits) {
		return (traits.userInterfaceStyle == UIUserInterfaceStyleDark)
		           ? [UIColor colorWithWhite:0.16 alpha:0.92]
		           : [UIColor colorWithWhite:0.76 alpha:0.92];
	}];
	_scroll = [[UIScrollView alloc] initWithFrame:self.bounds];
	_scroll.showsHorizontalScrollIndicator = NO;
	_scroll.alwaysBounceHorizontal = YES;
	[self addSubview:_scroll];
	_buttons = [NSMutableArray array];
	for (const auto &key : sdl::keys::row())
	{
		UIButton *button = [UIButton buttonWithType:UIButtonTypeCustom];
		[button setTitle:@(key.label.c_str()) forState:UIControlStateNormal];
		button.titleLabel.adjustsFontSizeToFitWidth = YES;
		button.titleLabel.minimumScaleFactor = 0.6;
		button.layer.cornerRadius = 5.0;
		button.tag = static_cast<NSInteger>(_buttons.count);
		if (key.kind == sdl::keys::Key::Kind::Repeat)
		{
			[button addTarget:self action:@selector(down:) forControlEvents:UIControlEventTouchDown];
			[button addTarget:self
			              action:@selector(up:)
			    forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside |
			                     UIControlEventTouchCancel];
		}
		else
		{
			/* when the finger lets go: sliding the row presses nothing */
			[button addTarget:self
			              action:@selector(down:)
			    forControlEvents:UIControlEventTouchUpInside];
		}
		[_buttons addObject:button];
		[_scroll addSubview:button];
	}
	[self showLit:0];
	return self;
}

- (CGSize)intrinsicContentSize
{
	return CGSizeMake(UIViewNoIntrinsicMetric, rowHeight);
}

- (void)layoutSubviews
{
	[super layoutSubviews];
	const UIEdgeInsets safe = self.safeAreaInsets;
	_scroll.frame = CGRectMake(safe.left, 0, self.bounds.size.width - safe.left - safe.right,
	                           self.bounds.size.height);
	const CGFloat room = _scroll.bounds.size.width - rowGap;
	const CGFloat step = std::clamp(room / static_cast<CGFloat>(sdl::keys::rowFirst), 34.0, 52.0);
	CGFloat x = rowGap;
	for (UIButton *button in _buttons)
	{
		button.frame = CGRectMake(x, 5.0, step - rowGap, self.bounds.size.height - 8.0);
		button.titleLabel.font = [UIFont systemFontOfSize:(step < 44.0) ? 13.0 : 15.0];
		x += step;
	}
	_scroll.contentSize = CGSizeMake(x, self.bounds.size.height);
}

- (void)down:(UIButton *)button
{
	std::ignore =
	    sdl_push_user_event(SDL_EVENT_USER_KEYROW, static_cast<int>((button.tag * 2) + 1));
}

- (void)up:(UIButton *)button
{
	std::ignore = sdl_push_user_event(SDL_EVENT_USER_KEYROW, static_cast<int>(button.tag * 2));
}

- (void)showLit:(uint32_t)lit
{
	for (UIButton *button in _buttons)
	{
		const bool on = (lit & (1u << button.tag)) != 0;
		button.backgroundColor = keyColor(on);
		button.selected = on;
		[button setTitleColor:on ? [UIColor whiteColor] : [UIColor labelColor]
		             forState:UIControlStateNormal];
	}
}
@end

static FRDPKeyRow *keyRow = nil;

void sdl::ios::keyRowLit(uint32_t lit)
{
	[keyRow showLit:lit];
}

sdl::ios::Mouse sdl::ios::mouse()
{
	if (UIDevice.currentDevice.userInterfaceIdiom != UIUserInterfaceIdiomPhone)
		return Mouse::Pointer;
	return UIAccessibilityIsAssistiveTouchRunning() ? Mouse::Fingers : Mouse::Moves;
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
	if (!keyRow)
		keyRow = [[FRDPKeyRow alloc] init];
	field.inputAccessoryView = keyRow;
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

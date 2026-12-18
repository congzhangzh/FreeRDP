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
#include "sdl_phone_mouse.hpp"
#include "sdl_utils.hpp"
#include "sdl_view_zoom.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <tuple>

#import <GameController/GameController.h>
#import <UIKit/UIGestureRecognizerSubclass.h>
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

bool sdl::ios::phone()
{
	return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPhone;
}

static void mouseTold(sdl::mouse::Told what, double a, double b)
{
	std::ignore = sdl_push_user_event(SDL_EVENT_USER_MOUSE, static_cast<int>(what),
	                                  static_cast<int>(std::lround(a * 64.0)),
	                                  static_cast<int>(std::lround(b * 64.0)));
}

static void tellLock(UIScene *scene) API_AVAILABLE(ios(14.0))
{
	UIPointerLockState *state = scene.pointerLockState;
	mouseTold(sdl::mouse::Told::Locked, state ? (state.locked ? 1 : 0) : -1, 0);
}

static UIWindow *uiWindow(SDL_Window *window)
{
	return (__bridge UIWindow *)SDL_GetPointerProperty(
	    SDL_GetWindowProperties(window), SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, nullptr);
}

/* The places of iOS's pointer. SDL has them too, but keeps them to itself in its relative mode and
 * never tells that the pointer left. */
@interface FRDPPointerWatch : NSObject <UIGestureRecognizerDelegate>
@end

/* a press of iOS's pointer that is no finger: it ends the hover, its place goes on here. It never
 * recognizes anything, the view gets its touches as ever. */
@interface FRDPPointerPress : UIGestureRecognizer
@end

@implementation FRDPPointerPress
- (void)tell:(NSSet<UITouch *> *)touches
{
	const CGPoint p = [touches.anyObject locationInView:self.view];
	mouseTold(sdl::mouse::Told::Hover, p.x, p.y);
}
- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
	[self tell:touches];
}
- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
	[self tell:touches];
}
- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
	[self tell:touches];
	mouseTold(sdl::mouse::Told::HoverEnd, 0, 0);
	self.state = UIGestureRecognizerStateFailed;
}
- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
	mouseTold(sdl::mouse::Told::HoverEnd, 0, 0);
	self.state = UIGestureRecognizerStateFailed;
}
@end

@implementation FRDPPointerWatch
- (void)hover:(UIHoverGestureRecognizer *)recognizer
{
	const CGPoint p = [recognizer locationInView:recognizer.view];
	switch (recognizer.state)
	{
		case UIGestureRecognizerStateBegan:
		case UIGestureRecognizerStateChanged:
			mouseTold(sdl::mouse::Told::Hover, p.x, p.y);
			break;
		case UIGestureRecognizerStateEnded:
		case UIGestureRecognizerStateCancelled:
			mouseTold(sdl::mouse::Told::HoverEnd, 0, 0);
			break;
		default:
			break;
	}
}

- (BOOL)gestureRecognizer:(UIGestureRecognizer *)one
    shouldRecognizeSimultaneouslyWithGestureRecognizer:(UIGestureRecognizer *)other
{
	return YES;
}

- (void)lockChanged:(NSNotification *)note
{
	if (@available(iOS 14.0, *))
		tellLock(note.userInfo[UIPointerLockStateSceneUserInfoKey]);
}
@end

/* iOS gives a mouse's movements to one block, SDL's, which drops them outside its relative mode.
 * Ours goes in front of it and adds them up for the main thread. */
static std::atomic<int64_t> movedSum{ 0 };

static void watchMovements() API_AVAILABLE(ios(14.0))
{
	static NSMapTable<GCMouse *, id> *ours = [NSMapTable weakToStrongObjectsMapTable];
	for (GCMouse *mouse in GCMouse.mice)
	{
		GCMouseMoved sdl = mouse.mouseInput.mouseMovedHandler;
		if (!sdl || (sdl == [ours objectForKey:mouse]))
			continue;
		GCMouseMoved both = ^(GCMouseInput *input, float x, float y) {
			/* 1/64 of a point; told once the last one is read, or a screen's width is together */
			const auto by = static_cast<int64_t>(std::lround(std::hypot(x, y) * 64.0F));
			if ((by > 0) && (movedSum.fetch_add(by) == 0))
				dispatch_async(dispatch_get_main_queue(), ^{
					mouseTold(sdl::mouse::Told::Moved,
					          static_cast<double>(movedSum.exchange(0)) / 64.0, 0);
				});
			sdl(input, x, y);
		};
		mouse.mouseInput.mouseMovedHandler = both;
		[ours setObject:mouse.mouseInput.mouseMovedHandler forKey:mouse];
	}
}

void sdl::ios::watchMouse(SDL_Window *window)
{
	UIWindow *uiwindow = uiWindow(window);
	UIView *view = uiwindow.rootViewController.view;
	if (!view)
		return;
	static FRDPPointerWatch *watch = nil;
	static __weak UIView *watched = nil;
	if (@available(iOS 14.0, *))
	{
		if (!watch)
		{
			watch = [[FRDPPointerWatch alloc] init];
			[NSNotificationCenter.defaultCenter addObserver:watch
			                                       selector:@selector(lockChanged:)
			                                           name:UIPointerLockStateDidChangeNotification
			                                         object:nil];
		}
		if (watched != view)
		{
			watched = view;
			auto *hover = [[UIHoverGestureRecognizer alloc] initWithTarget:watch
			                                                        action:@selector(hover:)];
			auto *press = [[FRDPPointerPress alloc] initWithTarget:nil action:nil];
			press.allowedTouchTypes = @[@(UITouchTypeIndirectPointer)];
			for (UIGestureRecognizer *one in @[hover, press])
			{
				one.delegate = watch;
				one.cancelsTouchesInView = NO;
				one.delaysTouchesEnded = NO;
				[view addGestureRecognizer:one];
			}
		}
		watchMovements();
		UIWindowScene *scene = uiwindow.windowScene;
		if (uiwindow.rootViewController.prefersPointerLocked && !scene.pointerLockState.locked)
		{
			[uiwindow.rootViewController setNeedsUpdateOfPrefersPointerLocked];
			/* iOS tells a change only: a lock it does not give is asked after */
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2),
			               dispatch_get_main_queue(), ^{
				               tellLock(scene);
			               });
		}
	}
}

void sdl::ios::pointerStyleChanged(SDL_Window *window)
{
	for (id<UIInteraction> one in uiWindow(window).rootViewController.view.interactions)
	{
		if ([one isKindOfClass:[UIPointerInteraction class]])
			[static_cast<UIPointerInteraction *>(one) invalidate];
	}
}

/* Where the on-screen keyboard is. SDL keeps that to itself. */
@interface FRDPKeyboardWatch : NSObject
@property(nonatomic, weak) UIView *view;
@end

@implementation FRDPKeyboardWatch
{
	int _now;
	int _told;
	BOOL _waits;
}

/* iOS tells a keyboard that comes several times, as gone in between when it gets our row: the last
 * word within a moment counts, the picture moves once */
- (void)tell:(int)points
{
	_now = points;
	if (_waits)
		return;
	_waits = YES;
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_MSEC), dispatch_get_main_queue(),
	               ^{
		               self->_waits = NO;
		               if (self->_now == self->_told)
			               return;
		               self->_told = self->_now;
		               std::ignore = sdl_push_user_event(SDL_EVENT_USER_KEYBOARD, self->_told);
	               });
}

- (void)changed:(NSNotification *)note
{
	UIView *view = self.view;
	NSValue *value = note.userInfo[UIKeyboardFrameEndUserInfoKey];
	UIScreen *screen = view.window.screen;
	if (!value || !screen)
		return;
	const CGRect frame = [view convertRect:value.CGRectValue
	                   fromCoordinateSpace:screen.coordinateSpace];
	const CGSize size = view.bounds.size;
	const sdl::view::Keyboard keyboard{ static_cast<float>(CGRectGetMinX(frame)),
		                                static_cast<float>(CGRectGetMinY(frame)),
		                                static_cast<float>(CGRectGetMaxX(frame)),
		                                static_cast<float>(CGRectGetMaxY(frame)) };
	[self tell:static_cast<int>(std::lround(sdl::view::coveredBy(
	               keyboard, static_cast<float>(size.width), static_cast<float>(size.height),
	               static_cast<float>(rowHeight))))];
}

- (void)gone:(NSNotification *)note
{
	[self tell:0];
}
@end

void sdl::ios::watchKeyboard(SDL_Window *window)
{
	static FRDPKeyboardWatch *watch = nil;
	if (!watch)
	{
		watch = [[FRDPKeyboardWatch alloc] init];
		NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
		/* "did" as well: while the phone turns, "will" comes before the view has its new size */
		for (NSNotificationName name in
		     @[ UIKeyboardWillChangeFrameNotification, UIKeyboardDidChangeFrameNotification ])
			[center addObserver:watch selector:@selector(changed:) name:name object:nil];
		[center addObserver:watch
		           selector:@selector(gone:)
		               name:UIKeyboardWillHideNotification
		             object:nil];
	}
	watch.view = uiWindow(window).rootViewController.view;
}

void sdl::ios::watchClipboard()
{
	static id watch = nil;
	if (watch)
		return;
	watch = [NSNotificationCenter.defaultCenter
	    addObserverForName:UIApplicationDidBecomeActiveNotification
	                object:nil
	                 queue:nil
	            usingBlock:^(NSNotification *) {
		            SDL_Event ev = {};
		            ev.clipboard.type = SDL_EVENT_CLIPBOARD_UPDATE;
		            ev.clipboard.timestamp = SDL_GetTicksNS();
		            ev.clipboard.owner = false;
		            std::ignore = SDL_PushEvent(&ev);
	            }];
}

int64_t sdl::ios::clipboardChange()
{
	return UIPasteboard.generalPasteboard.changeCount;
}

bool sdl::ios::clipboardHasText()
{
	UIPasteboard *board = UIPasteboard.generalPasteboard;
	return board.hasStrings || board.hasURLs;
}

std::string sdl::ios::clipboardText()
{
	UIPasteboard *board = UIPasteboard.generalPasteboard;
	/* a link copied in Safari can be there as a link alone */
	NSString *text = board.hasStrings ? board.string : board.URL.absoluteString;
	const char *utf8 = text.UTF8String;
	return utf8 ? utf8 : "";
}

std::string sdl::ios::rawKeyboard(SDL_Window *window)
{
	if (!window)
		return {};
	UIWindow *uiwindow = uiWindow(window);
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

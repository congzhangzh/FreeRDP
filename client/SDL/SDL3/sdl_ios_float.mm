/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the session's picture in a small window over other apps (iPhone and iPad)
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
#include "sdl_utils.hpp"

#include <tuple>

#import <AVFoundation/AVFoundation.h>
#import <AVKit/AVKit.h>
#import <UIKit/UIKit.h>

#include <freerdp/log.h>

#define TAG CLIENT_TAG("sdl.float")

/* iOS's Picture in Picture, in its form for video calls: the small window has no play and skip
 * buttons, only "close" and "back to the app". It can be watched, not typed into. The GPU is not
 * ours in the background, so SDL does not draw there: the pictures go into a video layer. */
@interface FRDPFloatView : UIView
@end

@implementation FRDPFloatView
+ (Class)layerClass
{
	return [AVSampleBufferDisplayLayer class];
}
@end

@interface FRDPFloat : NSObject <AVPictureInPictureControllerDelegate>
@property(nonatomic, readonly) bool floating;
@end

static void floatingChanged(void)
{
	std::ignore = sdl_push_user_event(SDL_EVENT_USER_FLOATING);
}

@implementation FRDPFloat
{
	AVPictureInPictureController *_controller;
	AVPictureInPictureVideoCallViewController *_content;
	FRDPFloatView *_view;
	CVPixelBufferPoolRef _pool;
	CMVideoFormatDescriptionRef _format;
	int _width;
	int _height;
	bool _failed;
}

- (instancetype)initOver:(UIView *)source
{
	self = [super init];
	if (!self)
		return nil;
	_content = [[AVPictureInPictureVideoCallViewController alloc] init];
	_content.preferredContentSize = source.bounds.size;
	_content.view.backgroundColor = [UIColor blackColor];
	_view = [[FRDPFloatView alloc] initWithFrame:_content.view.bounds];
	_view.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
	static_cast<AVSampleBufferDisplayLayer *>(_view.layer).videoGravity =
	    AVLayerVideoGravityResizeAspect;
	[_content.view addSubview:_view];

	auto from = [[AVPictureInPictureControllerContentSource alloc]
	    initWithActiveVideoCallSourceView:source
	                contentViewController:_content];
	_controller = [[AVPictureInPictureController alloc] initWithContentSource:from];
	_controller.delegate = self;
	/* when the user goes to another app, as a video call does */
	_controller.canStartPictureInPictureAutomaticallyFromInline = YES;
	return self;
}

- (void)dealloc
{
	[self dropPool];
}

- (void)dropPool
{
	if (_pool)
		CVPixelBufferPoolRelease(_pool);
	_pool = nullptr;
	if (_format)
		CFRelease(_format);
	_format = nullptr;
}

- (void)stop
{
	[_controller stopPictureInPicture];
}

- (void)shape:(int)width height:(int)height
{
	const CGSize size = CGSizeMake(width, height);
	if (!CGSizeEqualToSize(_content.preferredContentSize, size))
		_content.preferredContentSize = size;
}

- (bool)poolFor:(int)width height:(int)height
{
	if (_pool && (_width == width) && (_height == height))
		return true;
	[self dropPool];
	NSDictionary *attributes = @{
		(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
		(id)kCVPixelBufferWidthKey: @(width),
		(id)kCVPixelBufferHeightKey: @(height),
		(id)kCVPixelBufferIOSurfacePropertiesKey: @{}
	};
	if (CVPixelBufferPoolCreate(kCFAllocatorDefault, nullptr, (__bridge CFDictionaryRef)attributes,
	                            &_pool) != kCVReturnSuccess)
		return false;
	_width = width;
	_height = height;
	[self shape:width height:height];
	return true;
}

- (bool)show:(const SDL_Surface *)picture
{
	if (![self poolFor:picture->w height:picture->h])
		return false;
	CVPixelBufferRef pixels = nullptr;
	if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, _pool, &pixels) != kCVReturnSuccess)
		return false;
	bool ok = CVPixelBufferLockBaseAddress(pixels, 0) == kCVReturnSuccess;
	if (ok)
	{
		/* X: the session's pictures leave the alpha as it comes, the layer would use it */
		ok = SDL_ConvertPixels(picture->w, picture->h, SDL_PIXELFORMAT_BGRX32, picture->pixels,
		                       picture->pitch, SDL_PIXELFORMAT_BGRA32,
		                       CVPixelBufferGetBaseAddress(pixels),
		                       static_cast<int>(CVPixelBufferGetBytesPerRow(pixels)));
		CVPixelBufferUnlockBaseAddress(pixels, 0);
	}
	if (ok && !_format)
		ok = CMVideoFormatDescriptionCreateForImageBuffer(kCFAllocatorDefault, pixels, &_format) ==
		     noErr;
	CMSampleBufferRef sample = nullptr;
	if (ok)
	{
		const CMSampleTimingInfo now = { kCMTimeInvalid, CMClockGetTime(CMClockGetHostTimeClock()),
			                             kCMTimeInvalid };
		ok = CMSampleBufferCreateReadyWithImageBuffer(kCFAllocatorDefault, pixels, _format, &now,
		                                              &sample) == noErr;
	}
	CVPixelBufferRelease(pixels);
	if (!ok)
		return false;
	CFArrayRef list = CMSampleBufferGetSampleAttachmentsArray(sample, YES);
	if (list && (CFArrayGetCount(list) > 0))
		CFDictionarySetValue((CFMutableDictionaryRef)CFArrayGetValueAtIndex(list, 0),
		                     kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue);

	/* iOS 17 moved these from the layer to its renderer; both take the same messages */
	id<AVQueuedSampleBufferRendering> target =
	    static_cast<AVSampleBufferDisplayLayer *>(_view.layer);
	bool broken = false;
	if (@available(iOS 17.0, *))
	{
		auto renderer = static_cast<AVSampleBufferDisplayLayer *>(_view.layer).sampleBufferRenderer;
		target = renderer;
		broken = (renderer.status == AVQueuedSampleBufferRenderingStatusFailed) ||
		         renderer.requiresFlushToResumeDecoding;
	}
	else
	{
		auto layer = static_cast<AVSampleBufferDisplayLayer *>(_view.layer);
		broken = (layer.status == AVQueuedSampleBufferRenderingStatusFailed) ||
		         layer.requiresFlushToResumeDecoding;
	}
	if (broken)
	{
		if (!_failed)
			WLog_WARN(TAG, "the floating window's video layer failed: starting it again");
		[target flush];
	}
	_failed = broken;
	[target enqueueSampleBuffer:sample];
	CFRelease(sample);
	return true;
}

- (void)pictureInPictureControllerWillStartPictureInPicture:(AVPictureInPictureController *)c
{
	WLog_INFO(TAG, "the picture floats over the other app");
	_floating = true;
	floatingChanged();
}

- (void)pictureInPictureController:(AVPictureInPictureController *)c
    failedToStartPictureInPictureWithError:(NSError *)error
{
	WLog_WARN(TAG, "the picture can't float: %s", error.localizedDescription.UTF8String);
	_floating = false;
	floatingChanged();
}

- (void)pictureInPictureControllerDidStopPictureInPicture:(AVPictureInPictureController *)c
{
	WLog_INFO(TAG, "the picture doesn't float any more");
	_floating = false;
	floatingChanged();
}

- (void)pictureInPictureController:(AVPictureInPictureController *)c
    restoreUserInterfaceForPictureInPictureStopWithCompletionHandler:(void (^)(BOOL))done
{
	/* the session is what the app shows anyway */
	done(YES);
}
@end

/* main thread */
static FRDPFloat *s_float = nil;

namespace sdl::ios
{
void floatReady(SDL_Window *window)
{
	if (s_float)
		return;
	auto uiWindow = (__bridge UIWindow *)SDL_GetPointerProperty(
	    SDL_GetWindowProperties(window), SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, nullptr);
	UIView *view = uiWindow.rootViewController.view;
	if (!view)
		return;
	if (![AVPictureInPictureController isPictureInPictureSupported])
	{
		WLog_INFO(TAG, "no floating window on this device");
		return;
	}
	s_float = [[FRDPFloat alloc] initOver:view];
}

void floatShape(int width, int height)
{
	if (s_float)
		[s_float shape:width height:height];
}

bool floating()
{
	return s_float && s_float.floating;
}

bool floatPicture(const SDL_Surface *picture)
{
	return s_float && picture && [s_float show:picture];
}

void floatStop()
{
	if (s_float)
		[s_float stop];
}

void floatEnd()
{
	floatStop();
	s_float = nil;
}
} // namespace sdl::ios

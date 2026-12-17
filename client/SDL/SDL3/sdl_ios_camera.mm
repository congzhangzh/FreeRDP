/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * iPhone and iPad: what to do when iOS does not let the app use the camera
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
#include "sdl_shell_model.hpp"

#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>

#include <algorithm>

#include <freerdp/channels/rdpecam.h>
#include <freerdp/log.h>

#define TAG CLIENT_TAG("SDL.camera")

namespace
{
/* said once per connection: a program in the session may try again and again */
bool said = false;
UIWindow *cameraWindow = nil;

NSString *word(const char *en, const char *zh, const char *ja, const char *fr)
{
	const char *text = en;
	switch (sdl::shell::langOf(sdl::ios::language()))
	{
		case sdl::shell::Lang::Zh:
			text = zh;
			break;
		case sdl::shell::Lang::Ja:
			text = ja;
			break;
		case sdl::shell::Lang::Fr:
			text = fr;
			break;
		default:
			break;
	}
	return [NSString stringWithUTF8String:text];
}

void closeNotice()
{
	cameraWindow.hidden = YES;
	cameraWindow = nil;
}

UIWindowScene *sceneNow()
{
	UIWindowScene *scene = nil;
	for (UIScene *any in UIApplication.sharedApplication.connectedScenes)
	{
		if ([any isKindOfClass:[UIWindowScene class]])
			scene = static_cast<UIWindowScene *>(any);
	}
	return scene;
}

void present(UIAlertController *alert, UIWindowScene *scene)
{
	cameraWindow = [[UIWindow alloc] initWithWindowScene:scene];
	cameraWindow.windowLevel = UIWindowLevelAlert;
	cameraWindow.backgroundColor = UIColor.clearColor;
	cameraWindow.rootViewController = [[UIViewController alloc] init];
	cameraWindow.hidden = NO;
	[cameraWindow.rootViewController presentViewController:alert animated:YES completion:nil];
}

void sayRefused()
{
	UIWindowScene *scene = sceneNow();
	if (said || cameraWindow || !scene)
		return;
	said = true;

	UIAlertController *alert = [UIAlertController
	    alertControllerWithTitle:word("Camera", "摄像头", "カメラ", "Caméra")
	                     message:
	                         word("A program in the session wants to use the camera, but this app "
	                              "isn't allowed to. You can allow it in iOS Settings. iOS then "
	                              "closes this app: connect again afterwards.",
	                              "会话中的程序想使用摄像头，但此 App 没有权限。可以在 "
	                              "iOS“设置”中允许。之后 iOS 会关闭此 App，请重新连接。",
	                              "セッション内のプログラムがカメラを使おうとしましたが、このアプリ"
	                              "には許可がありません。iOSの「設定」で許可できます。変更するとiOS"
	                              "がこのアプリを終了するため、もう一度接続してください。",
	                              "Un programme de la session veut utiliser la caméra, mais cette "
	                              "app n'y est pas autorisée. Vous pouvez l'autoriser dans "
	                              "Réglages. iOS ferme alors l'app : reconnectez-vous ensuite.")
	              preferredStyle:UIAlertControllerStyleAlert];
	[alert addAction:[UIAlertAction
	                     actionWithTitle:word("Not now", "以后再说", "今はしない", "Plus tard")
	                               style:UIAlertActionStyleCancel
	                             handler:^(UIAlertAction *) {
		                             closeNotice();
	                             }]];
	[alert
	    addAction:[UIAlertAction
	                  actionWithTitle:word("Open Settings", "打开“设置”", "「設定」を開く",
	                                       "Ouvrir Réglages")
	                            style:UIAlertActionStyleDefault
	                          handler:^(UIAlertAction *) {
		                          closeNotice();
		                          [UIApplication.sharedApplication
		                                        openURL:[NSURL
		                                                    URLWithString:
		                                                        UIApplicationOpenSettingsURLString]
		                                        options:@{}
		                              completionHandler:nil];
	                          }]];
	present(alert, scene);
}

/* the camera the running session sends */
std::string lensNow;
/* told that it can't be used: a program in the session may try again and again */
std::string lensTold;
std::vector<sdl::ios::CameraLens> lenses;
bool lensesFresh = false;

NSString *nameOf(const std::string &id)
{
	for (const auto &lens : lenses)
	{
		if (lens.id == id)
			return [NSString stringWithUTF8String:lens.name.c_str()];
	}
	return word("The chosen camera", "所选的摄像头", "選んだカメラ", "La caméra choisie");
}

/* kept: the one that goes on, empty when no picture is sent */
void sayLensFailed(const std::string &failed, const std::string &kept)
{
	if (lensNow != failed)
		return; /* another one was picked meanwhile */
	if (!kept.empty())
	{
		lensNow = kept;
		sdl::ios::rememberLens(kept);
	}
	UIWindowScene *scene = sceneNow();
	if ((lensTold == failed) || cameraWindow || !scene)
		return;
	lensTold = failed;

	NSString *text =
	    kept.empty()
	        ? word("“{name}” can't be used now, so the program in the session gets no picture. You "
	               "can choose another camera in the bar, under More.",
	               "现在无法使用“{name}”，会话中的程序收不到画面。可以在工具栏的“更多”中选择其他"
	               "摄像头。",
	               "「{name}」は今使えないため、セッション内のプログラムに映像が届きません。バーの"
	               "「その他」で別のカメラを選べます。",
	               "« {name} » n'est pas utilisable pour le moment : le programme de la session ne "
	               "reçoit pas d'image. Vous pouvez choisir une autre caméra dans la barre, sous "
	               "Plus.")
	        : word("“{name}” can't be used now. “{kept}” goes on.",
	               "现在无法使用“{name}”，继续使用“{kept}”。",
	               "「{name}」は今使えません。「{kept}」を使い続けます。",
	               "« {name} » n'est pas utilisable pour le moment. « {kept} » continue.");
	text = [text stringByReplacingOccurrencesOfString:@"{name}" withString:nameOf(failed)];
	text = [text stringByReplacingOccurrencesOfString:@"{kept}" withString:nameOf(kept)];
	UIAlertController *alert =
	    [UIAlertController alertControllerWithTitle:word("Camera", "摄像头", "カメラ", "Caméra")
	                                        message:text
	                                 preferredStyle:UIAlertControllerStyleAlert];
	[alert addAction:[UIAlertAction actionWithTitle:word("OK", "好", "OK", "OK")
	                                          style:UIAlertActionStyleDefault
	                                        handler:^(UIAlertAction *) {
		                                        closeNotice();
	                                        }]];
	present(alert, scene);
}

std::vector<sdl::ios::CameraLens> findLenses()
{
	NSMutableArray<AVCaptureDeviceType> *types =
	    [NSMutableArray arrayWithObjects:AVCaptureDeviceTypeBuiltInWideAngleCamera,
	                                     AVCaptureDeviceTypeBuiltInUltraWideCamera,
	                                     AVCaptureDeviceTypeBuiltInTelephotoCamera, nil];
	if (@available(iOS 17.0, *))
		[types addObject:AVCaptureDeviceTypeExternal];
	NSArray<AVCaptureDevice *> *found =
	    [AVCaptureDeviceDiscoverySession
	        discoverySessionWithDeviceTypes:types
	                              mediaType:AVMediaTypeVideo
	                               position:AVCaptureDevicePositionUnspecified]
	        .devices;
	std::vector<sdl::ios::CameraLens> out;
	for (AVCaptureDevice *camera in found)
	{
		const std::string id = camera.uniqueID.UTF8String;
		if (!sdl::shell::lensIsGood(id))
		{
			WLog_WARN(TAG, "the camera %s is left out: its id can't be passed on",
			          camera.localizedName.UTF8String);
			continue;
		}
		out.push_back({ id, camera.localizedName.UTF8String });
	}
	/* the channel's own choice when it is told none */
	AVCaptureDevice *back =
	    [AVCaptureDevice defaultDeviceWithDeviceType:AVCaptureDeviceTypeBuiltInWideAngleCamera
	                                       mediaType:AVMediaTypeVideo
	                                        position:AVCaptureDevicePositionBack];
	if (back)
		std::stable_partition(out.begin(), out.end(), [back](const auto &lens)
		                      { return lens.id == back.uniqueID.UTF8String; });
	return out;
}
} // namespace

void sdl::ios::watchCamera()
{
	said = false;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		[NSNotificationCenter.defaultCenter addObserverForName:@RDPECAM_REFUSED_NOTIFICATION
		                                                object:nil
		                                                 queue:NSOperationQueue.mainQueue
		                                            usingBlock:^(NSNotification *) {
			                                            sayRefused();
		                                            }];
		[NSNotificationCenter.defaultCenter
		    addObserverForName:@RDPECAM_LENS_FAILED_NOTIFICATION
		                object:nil
		                 queue:NSOperationQueue.mainQueue
		            usingBlock:^(NSNotification *note) {
			            NSString *kept = note.userInfo[@RDPECAM_LENS_KEPT];
			            sayLensFailed(static_cast<NSString *>(note.object).UTF8String,
			                          kept ? kept.UTF8String : "");
		            }];
	});
}

const std::vector<sdl::ios::CameraLens> &sdl::ios::cameraLenses()
{
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		/* a camera on the USB port comes and goes */
		for (NSNotificationName name in
		     @[AVCaptureDeviceWasConnectedNotification, AVCaptureDeviceWasDisconnectedNotification])
			[NSNotificationCenter.defaultCenter addObserverForName:name
			                                                object:nil
			                                                 queue:NSOperationQueue.mainQueue
			                                            usingBlock:^(NSNotification *) {
				                                            lensesFresh = false;
			                                            }];
	});
	if (!lensesFresh)
	{
		lenses = findLenses();
		lensesFresh = true;
	}
	return lenses;
}

std::string sdl::ios::cameraLens()
{
	return lensNow;
}

void sdl::ios::startLens(const std::string &id)
{
	lensNow = id;
	lensTold.clear();
}

void sdl::ios::pickLens(const std::string &id)
{
	lensTold.clear();
	if (id == lensNow)
		return;
	lensNow = id;
	rememberLens(id);
	[NSNotificationCenter.defaultCenter
	    postNotificationName:@RDPECAM_LENS_NOTIFICATION
	                  object:[NSString stringWithUTF8String:id.c_str()]];
}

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

#import <UIKit/UIKit.h>

#include <freerdp/channels/rdpecam.h>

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

void sayRefused()
{
	UIWindowScene *scene = nil;
	for (UIScene *any in UIApplication.sharedApplication.connectedScenes)
	{
		if ([any isKindOfClass:[UIWindowScene class]])
			scene = static_cast<UIWindowScene *>(any);
	}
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

	cameraWindow = [[UIWindow alloc] initWithWindowScene:scene];
	cameraWindow.windowLevel = UIWindowLevelAlert;
	cameraWindow.backgroundColor = UIColor.clearColor;
	cameraWindow.rootViewController = [[UIViewController alloc] init];
	cameraWindow.hidden = NO;
	[cameraWindow.rootViewController presentViewController:alert animated:YES completion:nil];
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
	});
}

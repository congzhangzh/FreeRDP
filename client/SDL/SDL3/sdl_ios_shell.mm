/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the screens of an iPhone or iPad before any session window (SwiftUI, ios/)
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
#include "sdl_utils.hpp"

#include <freerdp/log.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <deque>
#include <functional>
#include <map>
#include <utility>

#import <AVFAudio/AVFAudio.h>
#import <UIKit/UIKit.h>

#import "ios/FRDPBridge.h"

/* Why native screens: an SDL window cannot share the screen with another one on iOS ("Only one
 * window allowed per display"), and lists, text fields and the system keyboard are what UIKit
 * and SwiftUI are for. SDL calls main() from its scene delegate; the screens run a nested run
 * loop there, in their own window on the same scene, and hide it before SDL makes the
 * session's window. They are SwiftUI (ios/FRDPShellUI.swift); what they ask of the client goes
 * through FRDPShellBridge, here, to the C++ model (sdl_shell_model), which the tests run on any
 * desktop. */

NSNotificationName const FRDPShellShownNotification = @"FRDPShellShownNotification";

namespace
{
using sdl::shell::Bookmark;
using sdl::shell::Transport;

/* what a session was started with */
struct SessionState
{
	std::string title;
	std::vector<sdl::shell::CodecRow> codecs;
	sdl::shell::Asked asked;
	std::string told; /* screensTold()'s last line */
};

struct ShellState
{
	std::string note;
	std::vector<std::string> args;
	SessionState picked; /* in the list, not started yet */
	std::map<uint32_t, SessionState> sessions;
	uint32_t seen = 0;
	bool there = false;               /* the app has a list */
	std::vector<std::string> running; /* titles, as the list shows them */
	std::string back;
	std::deque<sdl::ios::ListChoice> choices;
};

ShellState &state()
{
	static ShellState s;
	return s;
}

NSString *ns(const std::string &text)
{
	NSString *s = [NSString stringWithUTF8String:text.c_str()];
	return s ? s : @"";
}

std::string str(NSString *text)
{
	return text ? std::string(text.UTF8String) : std::string();
}

sdl::shell::Lang lang()
{
	return sdl::shell::langOf(sdl::ios::language());
}

const std::array<Transport, 4> kModes = { Transport::Auto, Transport::Quic, Transport::TcpUdp,
	                                      Transport::Tcp };

sdl::shell::Fields fieldsFrom(FRDPFields *fields)
{
	sdl::shell::Fields out;
	for (NSString *key in fields)
		out[str(key)] = str(fields[key]);
	return out;
}

FRDPFields *fieldsTo(const sdl::shell::Fields &fields)
{
	NSMutableDictionary<NSString *, NSString *> *out = [NSMutableDictionary dictionary];
	for (const auto &[key, value] : fields)
		out[ns(key)] = ns(value);
	return out;
}

/* The saved connections, as the desktop keeps them (rdp-kit-client app.py, profiles.json):
 * one JSON file, {name: {field: value}}, the switches as JSON booleans, the rest as text. */
const std::array<const char *, 6> kSwitches = { "stats",      "clipboard", "sound",
	                                            "microphone", "camera",    "remember_password" };

bool isSwitch(const std::string &key)
{
	return std::any_of(kSwitches.begin(), kSwitches.end(),
	                   [&](const char *name) { return key == name; });
}

NSURL *profilesURL()
{
	NSFileManager *files = NSFileManager.defaultManager;
	NSURL *dir = [files URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask]
	                 .firstObject;
	[files createDirectoryAtURL:dir withIntermediateDirectories:YES attributes:nil error:nil];
	return [dir URLByAppendingPathComponent:@"profiles.json"];
}

/* the list the UIKit screens kept in the app's defaults (until 2026-12-13): moved once */
NSString *const kOldKey = @"FreeRDP.connections";

std::vector<Bookmark> loadOld()
{
	std::vector<Bookmark> list;
	NSArray *saved = [[NSUserDefaults standardUserDefaults] arrayForKey:kOldKey];
	for (id entry in saved)
	{
		if (![entry isKindOfClass:[NSDictionary class]])
			continue;
		sdl::shell::Fields fields;
		for (id key in static_cast<NSDictionary *>(entry))
		{
			id value = static_cast<NSDictionary *>(entry)[key];
			if ([key isKindOfClass:[NSString class]] && [value isKindOfClass:[NSString class]])
				fields[str(key)] = str(value);
		}
		Bookmark b;
		if (sdl::shell::fromFields(fields, b))
			list.push_back(b);
	}
	return list;
}

void store(const std::vector<Bookmark> &list)
{
	NSMutableDictionary *out = [NSMutableDictionary dictionary];
	for (const auto &b : list)
	{
		NSMutableDictionary *entry = [NSMutableDictionary dictionary];
		for (const auto &[key, value] : sdl::shell::fieldsOf(b))
		{
			if (key == "name")
				continue; /* the name is the entry's key */
			if (isSwitch(key))
				entry[ns(key)] = @(value == "true");
			else
				entry[ns(key)] = ns(value);
		}
		out[ns(sdl::shell::title(b))] = entry;
	}
	NSData *data =
	    [NSJSONSerialization dataWithJSONObject:out
	                                    options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys
	                                      error:nil];
	[data writeToURL:profilesURL() atomically:YES];
}

std::vector<Bookmark> load()
{
	std::vector<Bookmark> list;
	NSData *data = [NSData dataWithContentsOfURL:profilesURL()];
	if (!data)
	{
		list = loadOld();
		if (!list.empty())
		{
			store(list);
			[[NSUserDefaults standardUserDefaults] removeObjectForKey:kOldKey];
		}
		return list;
	}
	id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
	if (![root isKindOfClass:[NSDictionary class]])
		return list;
	for (id name in static_cast<NSDictionary *>(root))
	{
		id entry = static_cast<NSDictionary *>(root)[name];
		if (![name isKindOfClass:[NSString class]] || ![entry isKindOfClass:[NSDictionary class]])
			continue;
		sdl::shell::Fields fields;
		for (id key in static_cast<NSDictionary *>(entry))
		{
			id value = static_cast<NSDictionary *>(entry)[key];
			if (![key isKindOfClass:[NSString class]])
				continue;
			if ([value isKindOfClass:[NSString class]])
				fields[str(key)] = str(value);
			else if ([value isKindOfClass:[NSNumber class]])
				fields[str(key)] = [value boolValue] ? "true" : "false";
		}
		fields["name"] = str(name);
		Bookmark b;
		if (sdl::shell::fromFields(fields, b))
			list.push_back(b);
	}
	return list;
}

std::string lower(std::string text)
{
	std::transform(text.begin(), text.end(), text.begin(),
	               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return text;
}

bool modeOfWord(NSString *word, Transport &mode)
{
	return sdl::shell::modeOf(str(word), mode);
}

/* iOS asks the user once, and keeps the answer: asked here, where the user just chose a connection
 * with the microphone on, not when a program on the server starts to record */
void askMicrophone()
{
	if (@available(iOS 17.0, *))
		[AVAudioApplication requestRecordPermissionWithCompletionHandler:^(BOOL granted) {
			WLog_INFO(CLIENT_TAG("SDL"), "the microphone: %s by the user",
			          granted ? "allowed" : "refused");
		}];
	else
		[AVAudioSession.sharedInstance requestRecordPermission:^(BOOL granted) {
			WLog_INFO(CLIENT_TAG("SDL"), "the microphone: %s by the user",
			          granted ? "allowed" : "refused");
		}];
}

void choose(sdl::ios::ListChoice::What what, const std::string &title)
{
	state().choices.push_back({ what, title });
	/* without a session nobody reads SDL's events, and SDL may not run yet */
	if (!state().sessions.empty())
		std::ignore = sdl_push_user_event(SDL_EVENT_USER_LIST);
}

SessionState *seenSession()
{
	const auto it = state().sessions.find(state().seen);
	return (it == state().sessions.end()) ? nullptr : &it->second;
}

FRDPFields *rowFields(const sdl::shell::CodecRow &row)
{
	return @{
		@"form": ns(sdl::shell::formWord(row.form)),
		@"name": ns(sdl::shell::rowName(row.form, lang())),
		@"on": row.on ? @"true" : @"false"
	};
}
} // namespace

@implementation FRDPShellBridge

+ (NSArray<FRDPFields *> *)connections
{
	auto list = load();
	std::sort(list.begin(), list.end(), [](const Bookmark &a, const Bookmark &b)
	          { return lower(sdl::shell::title(a)) < lower(sdl::shell::title(b)); });
	NSMutableArray *out = [NSMutableArray array];
	for (const auto &b : list)
	{
		auto fields = sdl::shell::fieldsOf(b);
		fields["name"] = sdl::shell::title(b);
		[out addObject:fieldsTo(fields)];
	}
	return out;
}

+ (FRDPFields *)emptyConnection
{
	auto fields = sdl::shell::fieldsOf(Bookmark());
	fields["host"] = "";
	return fieldsTo(fields);
}

+ (nullable NSString *)save:(FRDPFields *)fields replacing:(nullable NSString *)oldName
{
	Bookmark b;
	if (!sdl::shell::fromFields(fieldsFrom(fields), b))
		return @"Enter a name or a host first.";
	auto list = load();
	const std::string name = sdl::shell::title(b);
	const std::string old = str(oldName);
	list.erase(std::remove_if(list.begin(), list.end(),
	                          [&](const Bookmark &have)
	                          {
		                          const auto t = sdl::shell::title(have);
		                          return (t == name) || (!old.empty() && (t == old));
	                          }),
	           list.end());
	list.push_back(b);
	store(list);
	return nil;
}

+ (void)remove:(NSArray<NSString *> *)names
{
	auto list = load();
	for (NSString *name in names)
	{
		const std::string n = str(name);
		list.erase(std::remove_if(list.begin(), list.end(), [&](const Bookmark &have)
		                          { return sdl::shell::title(have) == n; }),
		           list.end());
	}
	store(list);
}

+ (NSString *)copyNameOf:(NSString *)name
{
	const auto list = load();
	const auto taken = [&](const std::string &candidate)
	{
		return std::any_of(list.begin(), list.end(), [&](const Bookmark &have)
		                   { return sdl::shell::title(have) == candidate; });
	};
	const std::string base = str(name) + " copy";
	std::string candidate = base;
	for (int n = 2; taken(candidate); n++)
		candidate = base + " " + std::to_string(n);
	return ns(candidate);
}

+ (NSString *)titleOf:(FRDPFields *)fields
{
	Bookmark b;
	b.name = str(fields[@"name"]);
	b.host = str(fields[@"host"]);
	return ns(sdl::shell::title(b));
}

+ (NSArray<FRDPFields *> *)codecRowsOf:(FRDPFields *)fields
{
	NSMutableArray *out = [NSMutableArray array];
	for (const auto &row : sdl::shell::orderOf(str(fields[@"gfx_order"]), sdl::shell::thisBuild()))
		[out addObject:rowFields(row)];
	return out;
}

+ (NSArray<FRDPFields *> *)defaultCodecRows
{
	NSMutableArray *out = [NSMutableArray array];
	for (const auto &row : sdl::shell::defaultCodecs(sdl::shell::thisBuild()))
		[out addObject:rowFields(row)];
	return out;
}

+ (FRDPFields *)codecFieldsOf:(NSArray<FRDPFields *> *)rows
{
	std::vector<sdl::shell::CodecRow> list;
	for (FRDPFields *row in rows)
	{
		sdl::shell::CodecRow r;
		if (sdl::shell::formOf(str(row[@"form"]), r.form))
		{
			r.on = [row[@"on"] isEqualToString:@"true"];
			list.push_back(r);
		}
	}
	return
	    @{ @"gfx": ns(sdl::shell::gfxList(list)), @"gfx_order": ns(sdl::shell::orderWord(list)) };
}

+ (BOOL)hasCamera
{
	return sdl::shell::thisBuild().camera ? YES : NO;
}

+ (NSArray<FRDPFields *> *)cameraLenses
{
	NSMutableArray *out = [NSMutableArray array];
	for (const auto &lens : sdl::ios::cameraLenses())
		[out addObject:@{ @"id": ns(lens.id), @"name": ns(lens.name) }];
	return out;
}

+ (NSArray<NSString *> *)transportModes
{
	NSMutableArray *out = [NSMutableArray array];
	for (const auto mode : kModes)
		[out addObject:ns(sdl::shell::modeWord(mode))];
	return out;
}

+ (NSString *)transportName:(NSString *)mode
{
	Transport t = Transport::Auto;
	return modeOfWord(mode, t) ? ns(sdl::shell::label(t, lang())) : @"";
}

+ (NSString *)transportHelp:(NSString *)mode
{
	Transport t = Transport::Auto;
	return modeOfWord(mode, t) ? ns(sdl::shell::help(t, lang())) : @"";
}

+ (NSString *)transportRefusal:(NSString *)mode
{
	Transport t = Transport::Auto;
	return modeOfWord(mode, t) ? ns(sdl::shell::refusal(t, sdl::shell::thisBuild(), lang())) : @"";
}

+ (NSArray<NSString *> *)logLevels
{
	NSMutableArray *out = [NSMutableArray array];
	for (const auto &level : sdl::shell::logLevels())
		[out addObject:ns(level)];
	return out;
}

+ (NSString *)keyringServiceOf:(FRDPFields *)fields
{
	Bookmark b;
	if (!sdl::shell::fromFields(fieldsFrom(fields), b) || b.user.empty())
		return @"";
	const std::string account = b.domain.empty() ? b.user : b.domain + "\\" + b.user;
	return ns(lower("rdp-kit-client/" + account + "@" + b.host + ":" + std::to_string(b.port)));
}

+ (nullable NSString *)connect:(FRDPFields *)fields password:(NSString *)password
{
	Bookmark b;
	if (!sdl::shell::fromFields(fieldsFrom(fields), b))
		return @"Enter a host to connect to.";
	const auto rows = sdl::shell::codecsOf(b, sdl::shell::thisBuild());
	if (sdl::shell::gfxList(rows).empty())
		return @"No codec is ticked: tick at least one, or choose Default order.";
	const std::string refused = sdl::shell::refusal(b.transport, sdl::shell::thisBuild(), lang());
	if (!refused.empty())
		return ns(refused);
	if (b.microphone)
		askMicrophone();
	/* iOS's own question about the camera comes when a program in the session first uses it */
	if (b.camera)
	{
		const auto &lenses = sdl::ios::cameraLenses();
		if (b.lens.empty() && !lenses.empty())
			b.lens = lenses.front().id;
		sdl::ios::watchCamera();
	}
	sdl::ios::startLens(b.camera ? b.lens : "");
	const CGSize screen = UIScreen.mainScreen.bounds.size;
	const sdl::shell::Pixels device = { static_cast<uint32_t>(std::lround(screen.width)),
		                                static_cast<uint32_t>(std::lround(screen.height)) };
	state().args = sdl::shell::args(b, str(password), device);
	state().picked = { sdl::shell::title(b),
		               rows,
		               { b.serverScreens, b.size, sdl::shell::desktopSize(b, device) },
		               "" };
	choose(sdl::ios::ListChoice::What::Connect, state().picked.title);
	return nil;
}

+ (NSArray<NSString *> *)running
{
	NSMutableArray *out = [NSMutableArray array];
	for (const auto &title : state().running)
		[out addObject:ns(title)];
	return out;
}

+ (NSString *)back
{
	return ns(state().back);
}

+ (void)goBack
{
	choose(sdl::ios::ListChoice::What::Back, state().back);
}

+ (void)goTo:(NSString *)name
{
	choose(sdl::ios::ListChoice::What::Go, str(name));
}

+ (void)end:(NSString *)name
{
	choose(sdl::ios::ListChoice::What::End, str(name));
}

+ (NSString *)takeNote
{
	NSString *note = ns(state().note);
	state().note.clear();
	return note;
}

@end

namespace
{
UIWindow *shellWindow = nil;

UIWindowScene *sceneNow()
{
	UIWindowScene *any = nil;
	for (UIScene *scene in UIApplication.sharedApplication.connectedScenes)
	{
		if (![scene isKindOfClass:[UIWindowScene class]])
			continue;
		if (scene.activationState == UISceneActivationStateForegroundActive)
			return static_cast<UIWindowScene *>(scene);
		if (!any)
			any = static_cast<UIWindowScene *>(scene);
	}
	return any;
}
} // namespace

/* the list's window, in front, with what it says now */
static bool showList(const std::string &note, const std::vector<std::string> &running,
                     const std::string &back)
{
	@autoreleasepool
	{
		auto &s = state();
		s.there = true;
		if (!note.empty())
			s.note = s.note.empty() ? note : (s.note + "\n" + note);
		s.running = running;
		s.back = back;

		if (!shellWindow)
		{
			UIWindowScene *scene = sceneNow();
			Class screens = NSClassFromString(@"FRDPShellUI");
			if (!scene || !screens || ![screens conformsToProtocol:@protocol(FRDPShellUIMaker)])
				return false;
			shellWindow = [[UIWindow alloc] initWithWindowScene:scene];
			shellWindow.frame = scene.coordinateSpace.bounds;
			/* above the session and its files, below the certificate page */
			shellWindow.windowLevel = UIWindowLevelNormal + 2;
			shellWindow.rootViewController = [screens makeShellController];
		}
		if (shellWindow.hidden || !shellWindow.isKeyWindow)
		{
			shellWindow.hidden = NO;
			[shellWindow makeKeyAndVisible];
		}
		[NSNotificationCenter.defaultCenter postNotificationName:FRDPShellShownNotification
		                                                  object:nil];
	}
	return true;
}

bool sdl::ios::shell(const std::string &note)
{
	state().choices.clear();
	if (!showList(note, {}, {}))
		return false;

	/* the session starts after Connect: until then UIKit runs here (SDL called main() from its
	 * scene delegate, inside the run loop; a nested one serves the screens) */
	while (listChoice().what != ListChoice::What::Connect)
	{
		@autoreleasepool
		{
			[[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
			                         beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.25]];
		}
	}

	return true;
}

void sdl::ios::listOpen(const std::string &note, const std::vector<std::string> &running,
                        const std::string &back)
{
	if (!showList(note, running, back))
		WLog_WARN(CLIENT_TAG("SDL"), "the list of computers can't be shown");
}

void sdl::ios::listClose()
{
	@autoreleasepool
	{
		if (!shellWindow || shellWindow.hidden)
			return;
		[shellWindow endEditing:YES];
		shellWindow.hidden = YES;
		/* the session's window has the keys again */
		for (UIWindow *window in sceneNow().windows)
		{
			if (!window.hidden && (window.windowLevel == UIWindowLevelNormal))
			{
				[window makeKeyWindow];
				break;
			}
		}
	}
}

bool sdl::ios::listThere()
{
	return state().there;
}

void sdl::ios::listAsked()
{
	if (state().there)
		choose(ListChoice::What::Open, "");
}

sdl::ios::ListChoice sdl::ios::listChoice()
{
	auto &choices = state().choices;
	if (choices.empty())
		return {};
	auto choice = choices.front();
	choices.pop_front();
	return choice;
}

void sdl::ios::listTake(std::vector<std::string> &args, std::string &title)
{
	args.clear();
	args.swap(state().args);
	title = state().picked.title;
}

void sdl::ios::sessionStarts(uint32_t session)
{
	state().sessions[session] = state().picked;
	sessionSeen(session);
}

void sdl::ios::sessionSeen(uint32_t session)
{
	state().seen = session;
}

void sdl::ios::sessionEnded(uint32_t session)
{
	state().sessions.erase(session);
	if (state().seen == session)
		state().seen = 0;
}

@interface FRDPSwipe : NSObject <UIGestureRecognizerDelegate>
@end

@implementation FRDPSwipe
/* Only from the top: everywhere else a move to the right is the desktop's */
- (BOOL)gestureRecognizer:(UIGestureRecognizer *)swipe shouldReceiveTouch:(UITouch *)touch
{
	UIView *view = swipe.view;
	return (touch.type == UITouchTypeDirect) &&
	       ([touch locationInView:view].y < (view.safeAreaInsets.top + 44.0));
}

- (BOOL)gestureRecognizer:(UIGestureRecognizer *)one
    shouldRecognizeSimultaneouslyWithGestureRecognizer:(UIGestureRecognizer *)other
{
	return YES;
}

- (void)swiped:(UISwipeGestureRecognizer *)swipe
{
	WLog_INFO(CLIENT_TAG("SDL"), "the computers: swiped");
	sdl::ios::listAsked();
}
@end

void sdl::ios::watchSwipe(SDL_Window *window)
{
	static FRDPSwipe *target = nil;
	static __weak UIView *watched = nil;
	auto uiwindow = (__bridge UIWindow *)SDL_GetPointerProperty(
	    SDL_GetWindowProperties(window), SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, nullptr);
	UIView *view = uiwindow.rootViewController.view;
	if (!state().there || !view || (watched == view))
		return;
	watched = view;
	if (!target)
		target = [[FRDPSwipe alloc] init];
	auto *swipe = [[UISwipeGestureRecognizer alloc] initWithTarget:target
	                                                        action:@selector(swiped:)];
	swipe.direction = UISwipeGestureRecognizerDirectionRight;
	swipe.delegate = target;
	[view addGestureRecognizer:swipe];
}

/* what the user changed in the running session, in the saved connection it was started from */
static void remember(const std::function<bool(Bookmark &)> &change)
{
	const auto *session = seenSession();
	if (!session)
		return;
	@autoreleasepool
	{
		auto list = load();
		const auto it = std::find_if(list.begin(), list.end(), [session](const Bookmark &have)
		                             { return sdl::shell::title(have) == session->title; });
		if ((it != list.end()) && change(*it))
			store(list);
	}
}

void sdl::ios::rememberScreen(uint32_t screen)
{
	remember([screen](Bookmark &have) { return std::exchange(have.screen, screen) != screen; });
}

void sdl::ios::rememberFinger(bool pointer)
{
	remember([pointer](Bookmark &have) { return std::exchange(have.pointer, pointer) != pointer; });
}

void sdl::ios::rememberLens(const std::string &id)
{
	remember([&id](Bookmark &have) { return std::exchange(have.lens, id) != id; });
}

namespace
{
UIWindow *certificateWindow = nil;
__weak UIWindow *certificateBefore = nil;

void closeCertificateWindow()
{
	if (!certificateWindow)
		return;
	certificateWindow.hidden = YES;
	certificateWindow.rootViewController = nil;
	certificateWindow = nil;
	if (certificateBefore && !certificateBefore.hidden)
		[certificateBefore makeKeyWindow];
}
} // namespace

std::shared_ptr<std::atomic<sdl::ios::Answer>>
sdl::ios::askCertificate(const std::string &server, const std::string &sha256)
{
	auto answer = std::make_shared<std::atomic<Answer>>(Answer::None);
	/* SDL's event loop runs the main run loop, and with it the main queue */
	dispatch_async(dispatch_get_main_queue(), ^{
	  @autoreleasepool
	  {
		  UIWindowScene *scene = sceneNow();
		  Class screens = NSClassFromString(@"FRDPShellUI");
		  if (!scene || ![screens conformsToProtocol:@protocol(FRDPShellUIMaker)])
		  {
			  answer->store(Answer::Cancel);
			  return;
		  }
		  closeCertificateWindow();
		  for (UIWindow *window in scene.windows)
		  {
			  if (window.isKeyWindow)
				  certificateBefore = window;
		  }
		  certificateWindow = [[UIWindow alloc] initWithWindowScene:scene];
		  certificateWindow.windowLevel = UIWindowLevelAlert;
		  certificateWindow.rootViewController =
		      [screens makeCertificateController:ns(server)
		                                  sha256:ns(sha256)
		                                  answer:^(BOOL trust) {
			                                answer->store(trust ? Answer::Trust : Answer::Cancel);
			                                closeCertificateWindow();
		                                  }];
		  [certificateWindow makeKeyAndVisible];
	  }
	});
	return answer;
}

void sdl::ios::dropCertificateQuestion()
{
	dispatch_async(dispatch_get_main_queue(), ^{
	  @autoreleasepool
	  {
		  closeCertificateWindow();
	  }
	});
}

/* over the session's picture, above the keyboard when that is open */
static void showLine(NSString *text)
{
	UIView *view = nil;
	for (UIWindow *window in sceneNow().windows)
	{
		if (window.isKeyWindow && !window.hidden && (window != shellWindow))
			view = window.rootViewController.view;
	}
	if (!view)
		return;

	UILabel *label = [[UILabel alloc] init];
	label.text = text;
	label.numberOfLines = 0;
	label.textAlignment = NSTextAlignmentCenter;
	label.textColor = UIColor.whiteColor;
	label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
	label.translatesAutoresizingMaskIntoConstraints = NO;

	UIView *plate = [[UIView alloc] init];
	plate.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.8];
	plate.layer.cornerRadius = 10.0;
	plate.userInteractionEnabled = NO; /* a tap there is the session's */
	plate.translatesAutoresizingMaskIntoConstraints = NO;
	[plate addSubview:label];
	[view addSubview:plate];

	UILayoutGuide *safe = view.safeAreaLayoutGuide;
	[NSLayoutConstraint activateConstraints:@[
		[label.topAnchor constraintEqualToAnchor:plate.topAnchor constant:8.0],
		[label.bottomAnchor constraintEqualToAnchor:plate.bottomAnchor constant:-8.0],
		[label.leadingAnchor constraintEqualToAnchor:plate.leadingAnchor constant:12.0],
		[label.trailingAnchor constraintEqualToAnchor:plate.trailingAnchor constant:-12.0],
		[plate.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
		[plate.widthAnchor constraintLessThanOrEqualToAnchor:safe.widthAnchor constant:-24.0],
		[plate.widthAnchor constraintLessThanOrEqualToConstant:520.0],
		[plate.bottomAnchor constraintEqualToAnchor:view.keyboardLayoutGuide.topAnchor
		                                   constant:-12.0]
	]];
	UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, text);
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
	  [UIView animateWithDuration:0.3
	      animations:^{
		    plate.alpha = 0.0;
	      }
	      completion:^(BOOL) {
		    [plate removeFromSuperview];
	      }];
	});
}

void sdl::ios::screensTold(uint32_t session, CLIENT_SCREENS_ANSWER answer, uint32_t width,
                           uint32_t height, size_t screens)
{
	dispatch_async(dispatch_get_main_queue(), ^{
	  @autoreleasepool
	  {
		  const auto it = state().sessions.find(session);
		  if ((it == state().sessions.end()) || (session != state().seen))
			  return;
		  auto &s = it->second;
		  WLog_INFO(CLIENT_TAG("SDL"), "the remote desktop: %ux%u asked for, %ux%u shown, %zu screens told",
		            s.asked.pixels.width, s.asked.pixels.height, width, height, screens);
		  const auto line =
		      sdl::shell::screensNote(answer, s.asked, { width, height }, screens, lang());
		  if (line.empty() || (line == s.told))
			  return;
		  s.told = line;
		  showLine(ns(line));
	  }
	});
}

std::string sdl::ios::language()
{
	@autoreleasepool
	{
		/* the language the app shows: iOS's per-app language, among those it has words for */
		NSString *shown = NSBundle.mainBundle.preferredLocalizations.firstObject;
		return str(shown ? shown : NSLocale.preferredLanguages.firstObject);
	}
}

std::string sdl::ios::endedNote(uint32_t session, const std::string &title, const std::string &why)
{
	const auto it = state().sessions.find(session);
	const auto &codecs = (it == state().sessions.end()) ? state().picked.codecs : it->second.codecs;
	return sdl::shell::endedNote(title, why, codecs, sdl::shell::langOf(language()));
}

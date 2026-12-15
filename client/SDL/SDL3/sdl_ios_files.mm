/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL client on iPhone and iPad: choose files to send, save the ones copied remotely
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

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>

#import <PhotosUI/PhotosUI.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <freerdp/log.h>

#include "sdl_clip.hpp"
#include "sdl_clip_files.hpp"

#define TAG CLIENT_TAG("SDL.files")

/* iOS has no clipboard that could promise files to another app, so both directions go through
 * iOS's own pickers. What is picked is copied into the app's temporary folder by iOS and stays
 * there as long as the server may read it; what is saved arrives there first and is moved to the
 * user's folder once it is whole. What is copied, and what the bar says of it, is in
 * sdl_clip_files (plain C++, tested anywhere). */

/* Photos as JPEG (and films as iOS converts them): many computers can't open HEIC. The original
 * is there through "Choose files". */
static const PHPickerConfigurationAssetRepresentationMode kPhotoMode =
    PHPickerConfigurationAssetRepresentationModeCompatible;

/* Over the session, but only the bar takes touches */
@interface FRDPFilesWindow : UIWindow
@property(nonatomic, weak) UIView *bar;
@end

@implementation FRDPFilesWindow
- (UIView *)hitTest:(CGPoint)point withEvent:(UIEvent *)event
{
	if (self.rootViewController.presentedViewController)
		return [super hitTest:point withEvent:event];
	UIView *bar = self.bar;
	if (!bar || bar.hidden ||
	    ![bar pointInside:[bar convertPoint:point fromView:self] withEvent:event])
		return nil;
	return [super hitTest:point withEvent:event];
}
@end

@interface FRDPFiles : UIViewController <UIDocumentPickerDelegate, PHPickerViewControllerDelegate>
- (void)showMenu;
- (void)start;
- (void)stop;
@end

namespace
{
FRDPFilesWindow *filesWindow = nil;
__weak UIWindow *windowBefore = nil;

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

NSString *word(const char *english)
{
	return ns(sdl::files::text(english, lang()));
}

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

/* The app's own copies: <tmp>/files/... A killed app leaves them, the next session's start does
 * not. */
NSURL *ownFolder()
{
	return [[NSURL fileURLWithPath:NSTemporaryDirectory()
	                   isDirectory:YES] URLByAppendingPathComponent:@"files" isDirectory:YES];
}

NSURL *newFolder()
{
	NSURL *folder = [ownFolder() URLByAppendingPathComponent:NSUUID.UUID.UUIDString
	                                             isDirectory:YES];
	NSError *error = nil;
	if ([NSFileManager.defaultManager createDirectoryAtURL:folder
	                           withIntermediateDirectories:YES
	                                            attributes:nil
	                                                 error:&error])
		return folder;
	WLog_WARN(TAG, "no folder for the files: %s", error.localizedDescription.UTF8String);
	return nil;
}

void removeItem(NSURL *url)
{
	if (url)
		[NSFileManager.defaultManager removeItemAtURL:url error:nil];
}

std::optional<uint64_t> freeSpace()
{
	@autoreleasepool
	{
		/* what iOS can make free for something the user asked for, caches included */
		NSNumber *bytes = nil;
		NSURL *folder = [NSURL fileURLWithPath:NSTemporaryDirectory() isDirectory:YES];
		if (![folder getResourceValue:&bytes
		                       forKey:NSURLVolumeAvailableCapacityForImportantUsageKey
		                        error:nil] ||
		    !bytes || (bytes.longLongValue <= 0))
			return std::nullopt;
		return static_cast<uint64_t>(bytes.longLongValue);
	}
}

/* Move a whole file into the user's folder, never over another one. The folder may be iCloud's
 * or another app's: hence the coordinator. Any thread but the main one. */
sdl::files::Place placeFile(NSURL *folder, const std::string &path, const std::string &name)
{
	@autoreleasepool
	{
		NSFileManager *files = [[NSFileManager alloc] init];
		NSURL *from = [NSURL fileURLWithPath:ns(path) isDirectory:NO];
		NSURL *to = [folder URLByAppendingPathComponent:ns(name) isDirectory:NO];
		__block auto result = sdl::files::Place::Failed;
		NSError *refused = nil;
		NSFileCoordinator *coordinator = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
		[coordinator
		    coordinateWritingItemAtURL:to
		                       options:0
		                         error:&refused
		                    byAccessor:^(NSURL *actual) {
			                    if ([files fileExistsAtPath:actual.path])
			                    {
				                    result = sdl::files::Place::Taken;
				                    return;
			                    }
			                    /* not by NSURL, which takes accents apart (e + U+0301): the name as
			                     * it was copied; and it never replaces a file */
			                    const auto exact =
			                        str(actual.URLByDeletingLastPathComponent.path) + "/" + name;
			                    if (renamex_np(path.c_str(), exact.c_str(), RENAME_EXCL) == 0)
			                    {
				                    result = sdl::files::Place::Ok;
				                    return;
			                    }
			                    if (errno == EEXIST)
			                    {
				                    result = sdl::files::Place::Taken;
				                    return;
			                    }
			                    /* another volume, or one that can't do that */
			                    NSError *error = nil;
			                    if ([files moveItemAtURL:from toURL:actual error:&error])
				                    result = sdl::files::Place::Ok;
			                    else if ((error.code == NSFileWriteFileExistsError) &&
			                             [error.domain isEqualToString:NSCocoaErrorDomain])
				                    result = sdl::files::Place::Taken;
			                    else
			                    {
				                    WLog_WARN(TAG, "a file could not be moved to the folder: %s",
				                              error.localizedDescription.UTF8String);
				                    /* to another volume a move is a copy: no half of one there */
				                    [files removeItemAtURL:actual error:nil];
			                    }
		                    }];
		if (refused)
			WLog_WARN(TAG, "the folder could not be written: %s",
			          refused.localizedDescription.UTF8String);
		return result;
	}
}
} // namespace

@implementation FRDPFiles
{
	UIView *_box;
	UILabel *_label;
	UIProgressView *_progress;
	UIButton *_button;
	NSTimer *_timer;
	sdl::files::Bar _shown;
	NSURL *_offered; /* the folder with the files the server may read */
	BOOL _choosingFolder;
	NSUInteger _picks; /* a picker's files that arrive after the next one was opened are late */
}

- (void)loadView
{
	self.view = [[UIView alloc] init];
	self.view.backgroundColor = UIColor.clearColor;

	UIVisualEffectView *box = [[UIVisualEffectView alloc]
	    initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemThickMaterial]];
	box.layer.cornerRadius = 14;
	box.clipsToBounds = YES;
	box.hidden = YES;
	_box = box;

	_label = [[UILabel alloc] init];
	_label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
	_label.adjustsFontForContentSizeCategory = YES;
	_label.numberOfLines = 0;

	_progress = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];

	_button = [UIButton buttonWithType:UIButtonTypeSystem];
	_button.titleLabel.font = [UIFont preferredFontForTextStyle:UIFontTextStyleHeadline];
	_button.titleLabel.adjustsFontForContentSizeCategory = YES;
	[_button setContentHuggingPriority:UILayoutPriorityRequired
	                           forAxis:UILayoutConstraintAxisHorizontal];
	[_button setContentCompressionResistancePriority:UILayoutPriorityRequired
	                                         forAxis:UILayoutConstraintAxisHorizontal];
	[_button addTarget:self action:@selector(pressed) forControlEvents:UIControlEventTouchUpInside];

	UIStackView *text = [[UIStackView alloc] initWithArrangedSubviews:@[_label, _progress]];
	text.axis = UILayoutConstraintAxisVertical;
	text.spacing = 6;
	UIStackView *row = [[UIStackView alloc] initWithArrangedSubviews:@[text, _button]];
	row.alignment = UIStackViewAlignmentCenter;
	row.spacing = 16;

	[box.contentView addSubview:row];
	[self.view addSubview:box];
	row.translatesAutoresizingMaskIntoConstraints = NO;
	box.translatesAutoresizingMaskIntoConstraints = NO;
	UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
	NSLayoutConstraint *wide = [box.widthAnchor constraintEqualToConstant:460];
	wide.priority = UILayoutPriorityDefaultHigh;
	[NSLayoutConstraint activateConstraints:@[
		[row.topAnchor constraintEqualToAnchor:box.contentView.topAnchor constant:10],
		[row.bottomAnchor constraintEqualToAnchor:box.contentView.bottomAnchor constant:-10],
		[row.leadingAnchor constraintEqualToAnchor:box.contentView.leadingAnchor constant:16],
		[row.trailingAnchor constraintEqualToAnchor:box.contentView.trailingAnchor constant:-16],
		[box.heightAnchor constraintGreaterThanOrEqualToConstant:52],
		wide,
		[box.widthAnchor constraintLessThanOrEqualToAnchor:safe.widthAnchor constant:-24],
		[box.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
		[box.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-12],
	]];
}

- (void)start
{
	[self loadViewIfNeeded];
	filesWindow.bar = _box;
	__weak FRDPFiles *weak = self;
	_timer = [NSTimer timerWithTimeInterval:0.25
	                                repeats:YES
	                                  block:^(NSTimer *) {
		                                  [weak update];
	                                  }];
	[NSRunLoop.mainRunLoop addTimer:_timer forMode:NSRunLoopCommonModes];
}

- (void)stop
{
	[_timer invalidate];
	_timer = nil;
	_picks++;
	if (self.presentedViewController)
		[self dismissViewControllerAnimated:NO completion:nil];
	[self giveKeyBack];
	removeItem(_offered);
	_offered = nil;
}

- (void)update
{
	auto clip = sdlClip::current();
	const auto bar = clip ? clip->copies().bar(lang(), SDL_GetTicks()) : sdl::files::Bar{};
	if (bar == _shown)
		return;
	if (bar.visible && (bar.text != _shown.text) && !bar.progress)
		UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, ns(bar.text));
	_shown = bar;
	_box.hidden = !bar.visible;
	_label.text = ns(bar.text);
	_progress.hidden = !bar.progress;
	_progress.progress = bar.progress.value_or(0.0F);
	_button.hidden = bar.button == sdl::files::Bar::Button::None;
	[UIView performWithoutAnimation:^{
		[self->_button setTitle:ns(bar.buttonText) forState:UIControlStateNormal];
		[self->_button layoutIfNeeded];
	}];
}

- (void)pressed
{
	auto clip = sdlClip::current();
	if (!clip)
		return;
	if (_shown.button == sdl::files::Bar::Button::Cancel)
		clip->cancelFiles();
	else if (_shown.button == sdl::files::Bar::Button::Save)
		[self chooseFolder];
}

/* SDL's window has the keyboard: it gets it back after a menu or a picker */
- (void)takeKey
{
	for (UIWindow *window in filesWindow.windowScene.windows)
	{
		if (window.isKeyWindow && (window != filesWindow))
			windowBefore = window;
	}
	[filesWindow makeKeyWindow];
}

- (void)giveKeyBack
{
	if (filesWindow.isKeyWindow && windowBefore && !windowBefore.hidden)
		[windowBefore makeKeyWindow];
}

- (void)show:(UIViewController *)controller
{
	[self takeKey];
	if (self.presentedViewController)
		[self dismissViewControllerAnimated:NO completion:nil];
	[self presentViewController:controller animated:YES completion:nil];
}

- (void)say:(const char *)english name:(NSString *)name
{
	if (auto clip = sdlClip::current())
		clip->copies().say(english, str(name), SDL_GetTicks());
}

- (void)showMenu
{
	auto clip = sdlClip::current();
	if (!clip)
		return;
	const bool takes = clip->takesFiles();
	const auto offer = clip->copies().offer();
	if (!takes && !offer)
	{
		[self say:"This host doesn't take files" name:nil];
		return;
	}

	UIAlertController *menu =
	    [UIAlertController alertControllerWithTitle:nil
	                                        message:nil
	                                 preferredStyle:UIAlertControllerStyleActionSheet];
	__weak FRDPFiles *weak = self;
	/* by value: the buttons outlive this method */
	const auto add = [menu, weak](NSString *title, void (^action)(FRDPFiles *))
	{
		[menu addAction:[UIAlertAction actionWithTitle:title
		                                         style:UIAlertActionStyleDefault
		                                       handler:^(UIAlertAction *) {
			                                       if (FRDPFiles *self = weak)
				                                       action(self);
		                                       }]];
	};
	if (offer)
	{
		NSString *save = [word("Save {files}")
		    stringByReplacingOccurrencesOfString:@"{files}"
		                              withString:ns(sdl::files::filesText(offer->files.size(),
		                                                                  lang()))];
		add(save, ^(FRDPFiles *files) {
			[files chooseFolder];
		});
	}
	if (takes)
	{
		add(word("Choose files"), ^(FRDPFiles *files) {
			[files chooseFiles];
		});
		add(word("Choose photos"), ^(FRDPFiles *files) {
			[files choosePhotos];
		});
	}
	[menu addAction:[UIAlertAction actionWithTitle:ns(sdl::shell::word("Cancel", lang()))
	                                         style:UIAlertActionStyleCancel
	                                       handler:^(UIAlertAction *) {
		                                       [weak giveKeyBack];
	                                       }]];
	/* an iPad shows it as a popover: at the place of the bar */
	menu.popoverPresentationController.sourceView = self.view;
	menu.popoverPresentationController.sourceRect =
	    CGRectMake(CGRectGetMidX(self.view.bounds), CGRectGetMaxY(self.view.bounds) - 12, 1, 1);
	[self show:menu];
}

/* To the server: from Files */

- (void)chooseFiles
{
	_choosingFolder = NO;
	UIDocumentPickerViewController *picker =
	    [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeItem]
	                                                                asCopy:YES];
	picker.allowsMultipleSelection = YES;
	picker.delegate = self;
	[self show:picker];
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller
{
	[self giveKeyBack];
}

- (void)documentPicker:(UIDocumentPickerViewController *)controller
    didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls
{
	[self giveKeyBack];
	if (urls.count == 0)
		return;
	if (_choosingFolder)
		[self saveTo:urls.firstObject];
	else
		[self offer:urls photos:NO];
}

/* To the server: from Photos. The picker runs outside the app, which needs no access to the
 * photos. */

- (void)choosePhotos
{
	PHPickerConfiguration *configuration = [[PHPickerConfiguration alloc] init];
	configuration.selectionLimit = 0;
	configuration.preferredAssetRepresentationMode = kPhotoMode;
	PHPickerViewController *picker =
	    [[PHPickerViewController alloc] initWithConfiguration:configuration];
	picker.delegate = self;
	[self show:picker];
}

- (void)picker:(PHPickerViewController *)picker
    didFinishPicking:(NSArray<PHPickerResult *> *)results
{
	[picker dismissViewControllerAnimated:YES completion:nil];
	[self giveKeyBack];
	auto clip = sdlClip::current();
	if ((results.count == 0) || !clip)
		return;

	NSURL *folder = newFolder();
	if (!folder)
	{
		[self say:"Not enough free space on this device." name:nil];
		return;
	}
	/* from iCloud this may take a while */
	clip->copies().say("Getting the files…", "", SDL_GetTicks(), true);

	const NSUInteger pick = ++_picks;
	NSMutableArray *urls = [NSMutableArray arrayWithCapacity:results.count];
	__block NSString *failed = nil;
	dispatch_group_t all = dispatch_group_create();
	for (NSUInteger x = 0; x < results.count; x++)
	{
		[urls addObject:NSNull.null];
		NSItemProvider *item = results[x].itemProvider;
		UTType *wanted = [item hasItemConformingToTypeIdentifier:UTTypeMovie.identifier]
		                     ? UTTypeMovie
		                     : UTTypeImage;
		/* the first one is the form iOS chose for kPhotoMode */
		NSString *type = nil;
		for (NSString *have in item.registeredTypeIdentifiers)
		{
			if (!type && [[UTType typeWithIdentifier:have] conformsToType:wanted])
				type = have;
		}
		NSString *title = item.suggestedName ? item.suggestedName : @"photo";
		if (!type)
		{
			failed = title;
			continue;
		}
		dispatch_group_enter(all);
		[item loadFileRepresentationForTypeIdentifier:type
		                            completionHandler:^(NSURL *url, NSError *error) {
			                            /* the file is gone when this returns: a folder for each,
			                             * two photos may have one name */
			                            NSURL *to = nil;
			                            if (url)
			                            {
				                            NSURL *own =
				                                [folder URLByAppendingPathComponent:@(x).stringValue
				                                                        isDirectory:YES];
				                            to = [own
				                                URLByAppendingPathComponent:url.lastPathComponent];
				                            NSFileManager *files = [[NSFileManager alloc] init];
				                            if (![files createDirectoryAtURL:own
				                                    withIntermediateDirectories:YES
				                                                     attributes:nil
				                                                          error:&error] ||
				                                (![files moveItemAtURL:url toURL:to error:nil] &&
				                                 ![files copyItemAtURL:url toURL:to error:&error]))
					                            to = nil;
			                            }
			                            dispatch_async(dispatch_get_main_queue(), ^{
				                            if (to)
					                            urls[x] = to;
				                            else
				                            {
					                            WLog_WARN(TAG, "a photo could not be read: %s",
					                                      error.localizedDescription.UTF8String);
					                            failed = title;
				                            }
				                            dispatch_group_leave(all);
			                            });
		                            }];
	}
	__weak FRDPFiles *weak = self;
	dispatch_group_notify(all, dispatch_get_main_queue(), ^{
		FRDPFiles *self = weak;
		if (self && (pick == self->_picks))
		{
			/* all or none: one that is missing would not be noticed */
			if (failed)
				[self say:"Can't read {name}" name:failed];
			else
				[self offer:urls photos:YES];
		}
		removeItem(folder);
	});
}

/* Offer the copies iOS made to the server: they move into a folder of one offer */
- (void)offer:(NSArray<NSURL *> *)urls photos:(BOOL)photos
{
	auto clip = sdlClip::current();
	if (!clip)
		return;
	_picks++;
	NSURL *folder = newFolder();
	if (!folder)
	{
		[self say:"Not enough free space on this device." name:nil];
		return;
	}

	std::vector<std::string> names;
	for (NSURL *url in urls)
		names.push_back(str(url.lastPathComponent.precomposedStringWithCanonicalMapping));
	names = sdl::files::remoteNames(names);

	std::vector<sdl::files::Entry> files;
	std::vector<std::string> paths;
	const bool huge = clip->takesHugeFiles();
	for (NSUInteger x = 0; x < urls.count; x++)
	{
		NSURL *url = urls[x];
		/* not an NSURL: those take accents apart (e + U+0301), and the server gets the name from
		 * this path, which must also be the one on the disk */
		const auto to = str(folder.path) + "/" + names[x];
		NSNumber *directory = nil;
		NSNumber *size = nil;
		NSError *error = nil;
		[url getResourceValue:&directory forKey:NSURLIsDirectoryKey error:nil];
		const char *why = nullptr;
		if (directory.boolValue)
			why = "Folders can't be copied yet: choose the files in them.";
		else if (![url getResourceValue:&size forKey:NSURLFileSizeKey error:&error] || !size)
			why = "Can't read {name}";
		else if (!huge && (size.unsignedLongLongValue >= 0x7FFFFFFFULL))
			why = "This host takes files up to 2 GB: {name} is larger.";
		else if (rename(url.fileSystemRepresentation, to.c_str()) != 0)
		{
			WLog_WARN(TAG, "a chosen file can't be moved: %s", strerror(errno));
			why = "Can't read {name}";
		}
		if (why)
		{
			if (error)
				WLog_WARN(TAG, "a chosen file can't be read: %s",
				          error.localizedDescription.UTF8String);
			[self say:why name:url.lastPathComponent];
			removeItem(folder);
			return;
		}
		sdl::files::Entry entry;
		entry.index = static_cast<uint32_t>(x);
		entry.name = names[x];
		entry.size = size.unsignedLongLongValue;
		files.push_back(std::move(entry));
		paths.push_back(to);
	}

	bool jpeg = false; /* screenshots stay PNG: only what was made JPEG is said */
	for (NSURL *url in urls)
	{
		NSString *end = url.pathExtension.lowercaseString;
		jpeg = jpeg || (photos && ([end isEqualToString:@"jpeg"] || [end isEqualToString:@"jpg"]));
	}
	if (!clip->offerFiles(files, paths, jpeg))
	{
		[self say:"The session is not ready for files" name:nil];
		removeItem(folder);
		return;
	}
	WLog_INFO(TAG, "%" PRIuz " files offered to the server", files.size());
	removeItem(_offered);
	_offered = folder;
}

/* From the server */

- (void)chooseFolder
{
	_choosingFolder = YES;
	UIDocumentPickerViewController *picker =
	    [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeFolder]];
	picker.delegate = self;
	[self show:picker];
}

- (void)saveTo:(NSURL *)target
{
	auto clip = sdlClip::current();
	if (!clip)
		return;
	NSURL *work = newFolder();
	if (!work)
	{
		[self say:"Not enough free space on this device." name:nil];
		return;
	}
	const BOOL scoped = [target startAccessingSecurityScopedResource];
	const bool started = clip->saveFiles(
	    str(work.path), freeSpace, [target](const std::string &path, const std::string &name)
	    { return placeFile(target, path, name); },
	    [target, work, scoped]
	    {
		    @autoreleasepool
		    {
			    removeItem(work);
			    if (scoped)
				    [target stopAccessingSecurityScopedResource];
		    }
	    });
	if (started)
		return;
	if (scoped)
		[target stopAccessingSecurityScopedResource];
	removeItem(work);
	/* while the folder was being chosen */
	if (!clip->copies().offer())
		[self say:"The copy stopped: something else was copied in the session." name:nil];
}

@end

sdl::ios::FilesState sdl::ios::filesState()
{
	auto clip = sdlClip::current();
	if (!clip || !clip->isConnected())
		return FilesState::Hidden;
	return (clip->takesFiles() || clip->copies().offer()) ? FilesState::Ready : FilesState::Refused;
}

bool sdl::ios::filesBusy()
{
	auto clip = sdlClip::current();
	return clip && clip->copies().busy(SDL_GetTicks());
}

void sdl::ios::filesMenu()
{
	@autoreleasepool
	{
		if (filesState() != FilesState::Hidden)
			[static_cast<FRDPFiles *>(filesWindow.rootViewController) showMenu];
	}
}

void sdl::ios::filesSession(bool started)
{
	@autoreleasepool
	{
		if (filesWindow)
		{
			[static_cast<FRDPFiles *>(filesWindow.rootViewController) stop];
			filesWindow.hidden = YES;
			filesWindow.rootViewController = nil;
			filesWindow = nil;
		}
		removeItem(ownFolder());
		UIWindowScene *scene = started ? sceneNow() : nil;
		if (!scene)
			return;

		FRDPFiles *files = [[FRDPFiles alloc] init];
		filesWindow = [[FRDPFilesWindow alloc] initWithWindowScene:scene];
		/* below the certificate page */
		filesWindow.windowLevel = UIWindowLevelNormal + 1;
		filesWindow.backgroundColor = UIColor.clearColor;
		filesWindow.rootViewController = files;
		filesWindow.hidden = NO;
		[files start];
	}
}

static std::string lostCopy;

void sdl::ios::filesLost(const std::string &line)
{
	lostCopy = line;
}

std::string sdl::ios::filesLost()
{
	std::string line;
	line.swap(lostCopy);
	return line;
}

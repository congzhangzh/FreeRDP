/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the connection list of an iPhone or iPad (UIKit, before any session window)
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

#include <algorithm>
#include <array>

#import <UIKit/UIKit.h>

#import "ios/FRDPBridge.h"

/* Why a native list: an SDL window cannot share the screen with another one on iOS ("Only one
 * window allowed per display"), and a list, text fields and the system keyboard are what UIKit
 * is for. SDL calls main() from its scene delegate; the list runs a nested run loop there, in
 * its own window on the same scene, and hides it before SDL makes the session's window. */

namespace
{
using sdl::shell::Bookmark;
using sdl::shell::Transport;

struct ShellState
{
	sdl::shell::Lang lang = sdl::shell::Lang::En;
	std::vector<Bookmark> list;
	std::string note;
	bool done = false;
	std::vector<std::string> args;
	std::string title;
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

NSString *W(const char *english)
{
	return ns(sdl::shell::word(english, state().lang));
}

const std::array<Transport, 4> kModes = { Transport::Auto, Transport::Quic, Transport::TcpUdp,
	                                      Transport::Tcp };

/* the list in the app's own defaults; the password is never kept */
NSString *const kKey = @"FreeRDP.connections";

void load()
{
	std::vector<Bookmark> list;
	NSArray *saved = [[NSUserDefaults standardUserDefaults] arrayForKey:kKey];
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
	state().list = list;
}

void save()
{
	NSMutableArray *out = [NSMutableArray array];
	for (const auto &b : state().list)
	{
		NSMutableDictionary *entry = [NSMutableDictionary dictionary];
		for (const auto &[key, value] : sdl::shell::fieldsOf(b))
			entry[ns(key)] = ns(value);
		[out addObject:entry];
	}
	[[NSUserDefaults standardUserDefaults] setObject:out forKey:kKey];
}

NSInteger modeIndex(Transport mode)
{
	for (size_t x = 0; x < kModes.size(); x++)
	{
		if (kModes[x] == mode)
			return static_cast<NSInteger>(x);
	}
	return 0;
}

void tell(UIViewController *over, NSString *title, NSString *text)
{
	UIAlertController *alert =
	    [UIAlertController alertControllerWithTitle:title
	                                        message:text
	                                 preferredStyle:UIAlertControllerStyleAlert];
	[alert addAction:[UIAlertAction actionWithTitle:W("OK")
	                                          style:UIAlertActionStyleDefault
	                                        handler:nil]];
	[over presentViewController:alert animated:YES completion:nil];
}
} // namespace

/* One connection: its fields, the transport list with its gray help line, and in red why this
 * client cannot connect with the mode chosen. */
@interface FRDPEditController : UIViewController
- (instancetype)initWithBookmark:(const Bookmark &)bookmark index:(NSInteger)index;
- (void)selectMode:(NSInteger)index;
- (void)saveBookmark;
@end

@implementation FRDPEditController
{
	Bookmark _bookmark;
	NSInteger _index; /* -1: a new one */
	UITextField *_name;
	UITextField *_host;
	UITextField *_port;
	UITextField *_user;
	UITextField *_pin;
	UISegmentedControl *_mode;
	UILabel *_help;
	UILabel *_refusal;
	/* the ONE graphics form, explicit: a menu of what this build decodes, HEVC's depth below */
	sdl::shell::Graphics _graphics;
	UIButton *_codec;
	UISegmentedControl *_bits;
}

- (instancetype)initWithBookmark:(const Bookmark &)bookmark index:(NSInteger)index
{
	self = [super initWithNibName:nil bundle:nil];
	if (self)
	{
		_bookmark = bookmark;
		_index = index;
	}
	return self;
}

- (UILabel *)caption:(NSString *)text
{
	UILabel *label = [[UILabel alloc] init];
	label.text = text;
	label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
	label.textColor = UIColor.secondaryLabelColor;
	return label;
}

- (UITextField *)field:(NSString *)text placeholder:(NSString *)placeholder
{
	UITextField *field = [[UITextField alloc] init];
	field.text = text;
	field.placeholder = placeholder;
	field.borderStyle = UITextBorderStyleRoundedRect;
	field.autocorrectionType = UITextAutocorrectionTypeNo;
	field.autocapitalizationType = UITextAutocapitalizationTypeNone;
	field.spellCheckingType = UITextSpellCheckingTypeNo;
	field.clearButtonMode = UITextFieldViewModeWhileEditing;
	return field;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.view.backgroundColor = UIColor.systemBackgroundColor;
	self.title = ns(_bookmark.host.empty() ? sdl::shell::word("Empty connection", state().lang)
	                                       : sdl::shell::title(_bookmark));
	self.navigationItem.leftBarButtonItem =
	    [[UIBarButtonItem alloc] initWithTitle:W("Cancel")
	                                     style:UIBarButtonItemStylePlain
	                                    target:self
	                                    action:@selector(cancel)];
	self.navigationItem.rightBarButtonItem =
	    [[UIBarButtonItem alloc] initWithTitle:W("Save")
	                                     style:UIBarButtonItemStyleDone
	                                    target:self
	                                    action:@selector(saveBookmark)];

	_name = [self field:ns(_bookmark.name) placeholder:nil];
	_host = [self field:ns(_bookmark.host) placeholder:@"192.0.2.5"];
	_host.keyboardType = UIKeyboardTypeURL;
	_port = [self field:ns(std::to_string(_bookmark.port)) placeholder:@"3388"];
	_port.keyboardType = UIKeyboardTypeNumberPad;
	_user = [self field:ns(_bookmark.user) placeholder:nil];
	_user.textContentType = UITextContentTypeUsername;
	_pin = [self field:ns(_bookmark.pin)
	       placeholder:W("The server's certificate SHA-256 (optional)")];
	_pin.font = [UIFont monospacedSystemFontOfSize:12 weight:UIFontWeightRegular];

	NSMutableArray *labels = [NSMutableArray array];
	for (const auto mode : kModes)
		[labels addObject:ns(sdl::shell::label(mode, state().lang))];
	_mode = [[UISegmentedControl alloc] initWithItems:labels];
	_mode.selectedSegmentIndex = modeIndex(_bookmark.transport);
	/* "QUIC seulement" and "TCP seulement" fit a phone only when each segment takes what its
	 * words need */
	_mode.apportionsSegmentWidthsByContent = YES;
	[_mode setTitleTextAttributes:@{ NSFontAttributeName: [UIFont systemFontOfSize:13] }
	                     forState:UIControlStateNormal];
	[_mode addTarget:self
	              action:@selector(modeChanged)
	    forControlEvents:UIControlEventValueChanged];
	_help = [[UILabel alloc] init];
	_help.numberOfLines = 0;
	_help.font = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
	_help.textColor = UIColor.secondaryLabelColor;
	_refusal = [[UILabel alloc] init];
	_refusal.numberOfLines = 0;
	_refusal.font = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
	_refusal.textColor = UIColor.systemRedColor;

	_graphics = _bookmark.graphics;
	const auto offered = sdl::shell::forms(sdl::shell::thisBuild());
	if (!offered.empty() &&
	    std::none_of(offered.begin(), offered.end(), [&](const sdl::shell::Graphics &g)
	                 { return (g.codec == _graphics.codec) && (g.i444 == _graphics.i444); }))
		_graphics = offered.front(); /* saved by a build that decoded more */
	_codec = [UIButton buttonWithType:UIButtonTypeSystem];
	_codec.showsMenuAsPrimaryAction = YES;
	_codec.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
	_bits = [[UISegmentedControl alloc] initWithItems:@[
		ns(sdl::shell::bitsName(sdl::shell::Bits::Auto, state().lang)),
		ns(sdl::shell::bitsName(sdl::shell::Bits::Ten, state().lang)),
		ns(sdl::shell::bitsName(sdl::shell::Bits::Eight, state().lang))
	]];
	_bits.selectedSegmentIndex = static_cast<NSInteger>(_graphics.bits);
	[_bits addTarget:self
	              action:@selector(bitsChanged)
	    forControlEvents:UIControlEventValueChanged];
	UILabel *codecHelp = [[UILabel alloc] init];
	codecHelp.numberOfLines = 0;
	codecHelp.font = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
	codecHelp.textColor = UIColor.secondaryLabelColor;
	codecHelp.text = W("4:4:4 keeps coloured text sharp; 10-bit gives smoother gradients.");
	[self codecShow];

	UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[
		[self caption:W("Name")], _name, [self caption:W("Host")], _host, [self caption:W("Port")],
		_port, [self caption:W("User")], _user, [self caption:W("Certificate")], _pin,
		[self caption:W("Transport")], _mode, _help, _refusal, [self caption:W("Graphics codec")],
		_codec, _bits, codecHelp
	]];
	stack.axis = UILayoutConstraintAxisVertical;
	stack.spacing = 6;
	for (UIView *v in @[_host, _user, _mode, _help, _refusal, _bits])
		[stack setCustomSpacing:14 afterView:v];
	[stack setCustomSpacing:14 afterView:_port];
	[stack setCustomSpacing:14 afterView:_name];
	[stack setCustomSpacing:14 afterView:_pin];

	UIScrollView *scroll = [[UIScrollView alloc] init];
	scroll.keyboardDismissMode = UIScrollViewKeyboardDismissModeInteractive;
	scroll.alwaysBounceVertical = YES;
	scroll.translatesAutoresizingMaskIntoConstraints = NO;
	stack.translatesAutoresizingMaskIntoConstraints = NO;
	[scroll addSubview:stack];
	[self.view addSubview:scroll];

	UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
	UILayoutGuide *content = scroll.contentLayoutGuide;
	[NSLayoutConstraint activateConstraints:@[
		[scroll.topAnchor constraintEqualToAnchor:safe.topAnchor],
		[scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
		[scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
		/* the keyboard never covers the field being typed in */
		[scroll.bottomAnchor constraintEqualToAnchor:self.view.keyboardLayoutGuide.topAnchor],
		[stack.topAnchor constraintEqualToAnchor:content.topAnchor constant:16],
		[stack.bottomAnchor constraintEqualToAnchor:content.bottomAnchor constant:-16],
		[stack.leadingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.leadingAnchor
		                                    constant:16],
		[stack.trailingAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.trailingAnchor
		                                     constant:-16],
	]];
	[self modeChanged];
}

- (void)modeChanged
{
	const auto mode = kModes.at(static_cast<size_t>(MAX(0, _mode.selectedSegmentIndex)));
	_help.text = ns(sdl::shell::help(mode, state().lang));
	const auto why = sdl::shell::refusal(mode, sdl::shell::thisBuild(), state().lang);
	_refusal.text = ns(why);
	_refusal.hidden = why.empty();
}

/* the menu's title is the form chosen; its items every form this build decodes, the chosen one
 * ticked */
- (void)codecShow
{
	NSMutableArray<UIMenuElement *> *items = [NSMutableArray array];
	__weak FRDPEditController *weakSelf = self;
	for (const auto &g : sdl::shell::forms(sdl::shell::thisBuild()))
	{
		const sdl::shell::Codec codec = g.codec;
		const BOOL i444 = g.i444 ? YES : NO;
		UIAction *action = [UIAction actionWithTitle:ns(sdl::shell::formName(g))
		                                       image:nil
		                                  identifier:nil
		                                     handler:^(__unused UIAction *a) {
			                                     [weakSelf pickCodec:codec i444:i444];
		                                     }];
		action.state = ((g.codec == _graphics.codec) && (g.i444 == _graphics.i444))
		                   ? UIMenuElementStateOn
		                   : UIMenuElementStateOff;
		[items addObject:action];
	}
	_codec.menu = [UIMenu menuWithTitle:@"" children:items];
	[_codec setTitle:[ns(sdl::shell::formName(_graphics)) stringByAppendingString:@" ▾"]
	        forState:UIControlStateNormal];
	_bits.hidden = !sdl::shell::hasBits(_graphics.codec);
}

- (void)pickCodec:(sdl::shell::Codec)codec i444:(BOOL)i444
{
	_graphics.codec = codec;
	_graphics.i444 = (i444 == YES);
	if (!sdl::shell::hasBits(codec))
		_graphics.bits = sdl::shell::Bits::Auto;
	_bits.selectedSegmentIndex = static_cast<NSInteger>(_graphics.bits);
	[self codecShow];
}

- (void)bitsChanged
{
	const NSInteger i = MAX(0, _bits.selectedSegmentIndex);
	_graphics.bits = (i == 1)   ? sdl::shell::Bits::Ten
	                 : (i == 2) ? sdl::shell::Bits::Eight
	                            : sdl::shell::Bits::Auto;
}

- (void)selectMode:(NSInteger)index
{
	_mode.selectedSegmentIndex = index;
	[self modeChanged];
}

- (void)cancel
{
	[self.navigationController popViewControllerAnimated:YES];
}

- (void)saveBookmark
{
	const auto lang = state().lang;
	Bookmark b;
	b.name = str(_name.text);
	b.user = str(_user.text);
	b.transport = kModes.at(static_cast<size_t>(MAX(0, _mode.selectedSegmentIndex)));
	b.graphics = _graphics;
	sdl::shell::Fields fields = sdl::shell::fieldsOf(b);
	fields["host"] = str(_host.text);
	fields["port"] = str(_port.text);
	fields["pin"] = "";
	if (!sdl::shell::fromFields(fields, b))
	{
		tell(self, nil, W("A host is needed"));
		return;
	}
	const NSInteger port = _port.text.integerValue;
	if ((port < 1) || (port > 65535) ||
	    ![_port.text isEqualToString:[NSString stringWithFormat:@"%ld", (long)port]])
	{
		tell(self, nil, ns(sdl::shell::word("Not a port: 1 to 65535", lang)));
		return;
	}
	if (!sdl::shell::normalPin(str(_pin.text), b.pin))
	{
		tell(self, nil, W("Not a SHA-256: it takes 64 hex digits"));
		return;
	}
	auto &list = state().list;
	if ((_index >= 0) && (static_cast<size_t>(_index) < list.size()))
		list[static_cast<size_t>(_index)] = b;
	else
		list.push_back(b);
	save();
	[self.navigationController popViewControllerAnimated:YES];
}
@end

/* The saved connections. A tap connects (the password is asked each time); the (i) button
 * edits; a swipe deletes; "Paste link" makes a connection from the server's ready link. */
@interface FRDPListController : UITableViewController
- (void)refresh;
- (void)pasteLink;
- (void)editAt:(NSInteger)index;
- (void)connectAt:(NSInteger)index user:(NSString *)user password:(NSString *)password;
@end

@implementation FRDPListController

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.title = W("Saved connections");
	self.navigationItem.rightBarButtonItem =
	    [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemAdd
	                                                  target:self
	                                                  action:@selector(addEmpty)];
	self.navigationItem.leftBarButtonItem =
	    [[UIBarButtonItem alloc] initWithTitle:W("Paste link")
	                                     style:UIBarButtonItemStylePlain
	                                    target:self
	                                    action:@selector(pasteLink)];
}

- (void)viewWillAppear:(BOOL)animated
{
	[super viewWillAppear:animated];
	[self refresh];
}

- (void)refresh
{
	[self showNote];
	[self.tableView reloadData];
}

- (void)showNote
{
	const auto &note = state().note;
	if (note.empty())
	{
		self.tableView.tableHeaderView = nil;
		return;
	}
	UILabel *label = [[UILabel alloc] init];
	label.text = ns(note);
	label.numberOfLines = 0;
	label.textColor = UIColor.systemRedColor;
	label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
	const CGFloat width = self.tableView.bounds.size.width - 32;
	const CGSize size = [label sizeThatFits:CGSizeMake(width, CGFLOAT_MAX)];
	UIView *header = [[UIView alloc] initWithFrame:CGRectMake(0, 0, width + 32, size.height + 16)];
	label.frame = CGRectMake(16, 8, width, size.height);
	[header addSubview:label];
	self.tableView.tableHeaderView = header;
}

- (NSInteger)tableView:(UITableView *)tableView numberOfRowsInSection:(NSInteger)section
{
	return static_cast<NSInteger>(state().list.size());
}

- (UITableViewCell *)tableView:(UITableView *)tableView
         cellForRowAtIndexPath:(NSIndexPath *)indexPath
{
	UITableViewCell *cell = [tableView dequeueReusableCellWithIdentifier:@"connection"];
	if (!cell)
		cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle
		                              reuseIdentifier:@"connection"];
	const auto &b = state().list.at(static_cast<size_t>(indexPath.row));
	cell.textLabel.text = ns(sdl::shell::title(b));
	std::string detail = b.host + ":" + std::to_string(b.port) + " · " +
	                     sdl::shell::label(b.transport, state().lang);
	if (!b.user.empty())
		detail += " · " + b.user;
	cell.detailTextLabel.text = ns(detail);
	cell.detailTextLabel.textColor = UIColor.secondaryLabelColor;
	cell.accessoryType = UITableViewCellAccessoryDetailButton;
	return cell;
}

- (NSString *)tableView:(UITableView *)tableView titleForFooterInSection:(NSInteger)section
{
	/* an empty list says how to fill it */
	if (!state().list.empty())
		return nil;
	return [NSString stringWithFormat:@"+  ·  %@ (…#wt=…)", W("Paste link")];
}

- (void)tableView:(UITableView *)tableView didSelectRowAtIndexPath:(NSIndexPath *)indexPath
{
	[tableView deselectRowAtIndexPath:indexPath animated:YES];
	[self askAndConnect:indexPath.row];
}

- (void)tableView:(UITableView *)tableView
    accessoryButtonTappedForRowWithIndexPath:(NSIndexPath *)indexPath
{
	[self editAt:indexPath.row];
}

- (void)tableView:(UITableView *)tableView
    commitEditingStyle:(UITableViewCellEditingStyle)editingStyle
     forRowAtIndexPath:(NSIndexPath *)indexPath
{
	if (editingStyle != UITableViewCellEditingStyleDelete)
		return;
	auto &list = state().list;
	list.erase(list.begin() + indexPath.row);
	save();
	[tableView deleteRowsAtIndexPaths:@[indexPath]
	                 withRowAnimation:UITableViewRowAnimationAutomatic];
}

- (NSString *)tableView:(UITableView *)tableView
    titleForDeleteConfirmationButtonForRowAtIndexPath:(NSIndexPath *)indexPath
{
	return W("Delete");
}

- (void)addEmpty
{
	[self.navigationController
	    pushViewController:[[FRDPEditController alloc] initWithBookmark:Bookmark() index:-1]
	              animated:YES];
}

- (void)pasteLink
{
	Bookmark b;
	std::string why;
	if (!sdl::shell::parseLink(str(UIPasteboard.generalPasteboard.string), b, why))
	{
		tell(self, W("Paste link"), ns(sdl::shell::word(why, state().lang)));
		return;
	}
	/* a new connection, filled in: saved only when the user says so */
	[self.navigationController pushViewController:[[FRDPEditController alloc] initWithBookmark:b
	                                                                                     index:-1]
	                                     animated:YES];
}

- (void)editAt:(NSInteger)index
{
	if ((index < 0) || (static_cast<size_t>(index) >= state().list.size()))
		return;
	[self.navigationController
	    pushViewController:[[FRDPEditController alloc]
	                           initWithBookmark:state().list.at(static_cast<size_t>(index))
	                                      index:index]
	              animated:YES];
}

- (void)askAndConnect:(NSInteger)index
{
	const auto &b = state().list.at(static_cast<size_t>(index));
	const auto why = sdl::shell::refusal(b.transport, sdl::shell::thisBuild(), state().lang);
	if (!why.empty())
	{
		tell(self, ns(sdl::shell::title(b)), ns(why));
		return;
	}
	const bool askUser = b.user.empty();
	UIAlertController *ask =
	    [UIAlertController alertControllerWithTitle:ns(sdl::shell::title(b))
	                                        message:nil
	                                 preferredStyle:UIAlertControllerStyleAlert];
	if (askUser)
		[ask addTextFieldWithConfigurationHandler:^(UITextField *field) {
			field.placeholder = W("User");
			field.autocorrectionType = UITextAutocorrectionTypeNo;
			field.autocapitalizationType = UITextAutocapitalizationTypeNone;
			field.textContentType = UITextContentTypeUsername;
		}];
	[ask addTextFieldWithConfigurationHandler:^(UITextField *field) {
		field.placeholder = W("Password");
		field.secureTextEntry = YES;
		field.textContentType = UITextContentTypePassword;
	}];
	[ask addAction:[UIAlertAction actionWithTitle:W("Cancel")
	                                        style:UIAlertActionStyleCancel
	                                      handler:nil]];
	__weak UIAlertController *weakAsk = ask;
	[ask addAction:[UIAlertAction actionWithTitle:W("Connect")
	                                        style:UIAlertActionStyleDefault
	                                      handler:^(UIAlertAction *) {
		                                      NSArray<UITextField *> *fields = weakAsk.textFields;
		                                      [self
		                                          connectAt:index
		                                               user:askUser ? fields.firstObject.text : nil
		                                           password:fields.lastObject.text];
	                                      }]];
	[self presentViewController:ask animated:YES completion:nil];
}

- (void)connectAt:(NSInteger)index user:(NSString *)user password:(NSString *)password
{
	auto &list = state().list;
	if ((index < 0) || (static_cast<size_t>(index) >= list.size()))
		return;
	auto &b = list[static_cast<size_t>(index)];
	if (user.length > 0)
	{
		/* the user name is kept for the next time, never the password */
		b.user = str(user);
		save();
	}
	state().args = sdl::shell::args(b, str(password));
	state().title = sdl::shell::title(b);
	state().done = true;
}
@end

namespace
{
UIWindow *shellWindow = nil;
UINavigationController *shellNav = nil;
FRDPListController *shellList = nil;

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

bool sdl::ios::shell(const std::string &note, std::vector<std::string> &args, std::string &title)
{
	@autoreleasepool
	{
		auto &s = state();
		s.lang = sdl::shell::langOf(sdl::ios::language());
		s.note = note;
		s.done = false;
		s.args.clear();
		load();

		if (!shellWindow)
		{
			UIWindowScene *scene = sceneNow();
			if (!scene)
				return false;
			shellWindow = [[UIWindow alloc] initWithWindowScene:scene];
			shellWindow.frame = scene.coordinateSpace.bounds;
			/* the SwiftUI screens (ios/FRDPShellUI.swift), while they are being built: only when
			 * asked */
			const char *which = getenv("FREERDP_SHELL");
			Class swiftUI = NSClassFromString(@"FRDPShellUI");
			if (which && (strcmp(which, "swiftui") == 0) && swiftUI &&
			    [swiftUI conformsToProtocol:@protocol(FRDPShellUIMaker)])
			{
				shellWindow.rootViewController = [swiftUI makeShellController];
			}
			else
			{
				shellList = [[FRDPListController alloc] initWithStyle:UITableViewStyleInsetGrouped];
				shellNav = [[UINavigationController alloc] initWithRootViewController:shellList];
				/* the standard title: "Connexions enregistrées" does not fit a large one */
				shellNav.navigationBar.prefersLargeTitles = NO;
				shellWindow.rootViewController = shellNav;
			}
		}
		else
		{
			[shellNav popToRootViewControllerAnimated:NO];
			[shellList refresh];
		}
		shellWindow.hidden = NO;
		[shellWindow makeKeyAndVisible];
	}

	/* the session starts after Connect: until then UIKit runs here (SDL called main() from its
	 * scene delegate, inside the run loop; a nested one serves the list) */
	while (!state().done)
	{
		@autoreleasepool
		{
			[[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
			                         beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.25]];
		}
	}

	@autoreleasepool
	{
		[shellWindow endEditing:YES];
		shellWindow.hidden = YES;
	}
	args.swap(state().args);
	title = state().title;
	return true;
}

std::string sdl::ios::language()
{
	@autoreleasepool
	{
		return str(NSLocale.preferredLanguages.firstObject);
	}
}

std::string sdl::ios::endedNote(const std::string &title, const std::string &why)
{
	return sdl::shell::didNotConnect(title, why, sdl::shell::langOf(language()));
}

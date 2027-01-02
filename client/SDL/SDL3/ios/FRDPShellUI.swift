/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL client on iPhone and iPad: the screens before a session, in SwiftUI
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

import Security
import SwiftUI
import UIKit

/* The words: the English text is the key (the desktop app's own words, so its Chinese, Japanese
 * and French come with them: ios/Resources/<language>.lproj/Localizable.strings). {fields} are
 * filled in by name. */
func T(_ key: String) -> String {
	NSLocalizedString(key, comment: "")
}

func T(_ key: String, _ fields: [String: String]) -> String {
	var text = T(key)
	for (name, value) in fields {
		text = text.replacingOccurrences(of: "{\(name)}", with: value)
	}
	return text
}

@MainActor
@objc(FRDPShellUI)
final class FRDPShellUI: NSObject, FRDPShellUIMaker {
	static func makeShellController() -> UIViewController {
		UIHostingController(rootView: ConnectionsView())
	}

	static func makeCertificateController(
		_ server: String, sha256: String, answer: @escaping (Bool) -> Void
	) -> UIViewController {
		UIHostingController(rootView: CertificateView(server: server, sha256: sha256, answer: answer))
	}
}

typealias Fields = [String: String]

/* The password of a connection, in the iOS Keychain under the desktop's keyring account
 * (rdp-kit-client/<user>@<host>:<port>). */
enum Keyring {
	static func query(_ account: String) -> [String: Any] {
		[
			kSecClass as String: kSecClassGenericPassword,
			kSecAttrService as String: account,
			kSecAttrAccount as String: account,
		]
	}

	static func password(_ fields: Fields) -> String? {
		let account = FRDPShellBridge.keyringService(of: fields)
		if account.isEmpty {
			return nil
		}
		var q = query(account)
		q[kSecReturnData as String] = true
		q[kSecMatchLimit as String] = kSecMatchLimitOne
		var found: CFTypeRef?
		guard SecItemCopyMatching(q as CFDictionary, &found) == errSecSuccess,
			let data = found as? Data
		else {
			return nil
		}
		return String(data: data, encoding: .utf8)
	}

	/* nil, or why it was not saved */
	static func store(_ password: String, for fields: Fields) -> String? {
		let account = FRDPShellBridge.keyringService(of: fields)
		if account.isEmpty {
			return nil
		}
		let data = Data(password.utf8)
		var status = SecItemUpdate(
			query(account) as CFDictionary, [kSecValueData as String: data] as CFDictionary)
		if status == errSecItemNotFound {
			var add = query(account)
			add[kSecValueData as String] = data
			add[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
			status = SecItemAdd(add as CFDictionary, nil)
		}
		if status == errSecSuccess {
			return nil
		}
		let why = SecCopyErrorMessageString(status, nil) as String? ?? "OSStatus \(status)"
		return why
	}

	static func forget(_ fields: Fields) {
		let account = FRDPShellBridge.keyringService(of: fields)
		if !account.isEmpty {
			SecItemDelete(query(account) as CFDictionary)
		}
	}
}

/* What the screens share: the saved connections, the password ask, the notes */
@MainActor
final class Shell: ObservableObject {
	@Published var connections: [Fields] = []
	@Published var alert: String?
	@Published var asking: Fields?
	@Published var retry = false
	@Published var running: [String] = []
	@Published var back = ""

	init() {
		reload()
		NotificationCenter.default.addObserver(
			forName: Notification.Name("FRDPShellShownNotification"), object: nil, queue: .main
		) { [weak self] _ in
			MainActor.assumeIsolated {
				self?.reload()
				let note = FRDPShellBridge.takeNote()
				if !note.isEmpty {
					self?.alert = note
				}
			}
		}
	}

	func reload() {
		connections = FRDPShellBridge.connections()
		running = FRDPShellBridge.running()
		back = FRDPShellBridge.back()
	}

	func title(_ fields: Fields) -> String {
		FRDPShellBridge.title(of: fields)
	}

	/* Connect: the saved password, or ask for one when there is a user */
	func connect(_ fields: Fields) {
		/* it runs: go there, one session for each saved connection */
		if running.contains(title(fields)) {
			FRDPShellBridge.go(to: title(fields))
			return
		}
		let user = fields["user"] ?? ""
		if !user.isEmpty, fields["remember_password"] == "true",
			let password = Keyring.password(fields), !password.isEmpty
		{
			start(fields, password)
			return
		}
		if user.isEmpty {
			start(fields, "")
			return
		}
		retry = false
		asking = fields
	}

	func start(_ fields: Fields, _ password: String) {
		if let why = FRDPShellBridge.connect(fields, password: password) {
			alert = T(why)
		}
	}

	func delete(_ names: [String]) {
		for fields in connections where names.contains(title(fields)) {
			Keyring.forget(fields)
		}
		FRDPShellBridge.remove(names)
		reload()
	}

	func copy(_ fields: Fields) {
		var out = fields
		out["name"] = FRDPShellBridge.copyName(of: title(fields))
		if let why = FRDPShellBridge.save(out, replacing: nil) {
			alert = T(why)
		}
		reload()
	}
}

struct ConnectionsView: View {
	@StateObject private var shell = Shell()
	@State private var path: [Route] = []
	@State private var search = ""
	@State private var deleting: [String] = []
	@State private var settings = false

	enum Route: Hashable {
		case edit(Fields)
		case new(Fields)
	}

	var shown: [Fields] {
		if search.isEmpty {
			return shell.connections
		}
		return shell.connections.filter {
			shell.title($0).localizedCaseInsensitiveContains(search)
				|| ($0["host"] ?? "").localizedCaseInsensitiveContains(search)
		}
	}

	var body: some View {
		NavigationStack(path: $path) {
			list
				.navigationTitle(T("Saved connections"))
				.toolbar {
					ToolbarItem(placement: .navigationBarLeading) {
						Button {
							settings = true
						} label: {
							Image(systemName: "gearshape")
						}
						.accessibilityLabel(T("Settings"))
					}
					ToolbarItem(placement: .navigationBarTrailing) { newMenu }
					ToolbarItem(placement: .bottomBar) {
						if !shell.back.isEmpty {
							Button {
								FRDPShellBridge.goBack()
							} label: {
								/* a Label loses its words in this bar */
								HStack {
									Image(systemName: "chevron.backward").accessibilityHidden(true)
									Text(T("Back to {name}", ["name": shell.back])).lineLimit(1)
								}
							}
						}
					}
				}
				.navigationDestination(for: Route.self) { route in
					switch route {
						case .edit(let fields):
							EditorView(shell: shell, saved: fields, isNew: false)
						case .new(let fields):
							EditorView(shell: shell, saved: fields, isNew: true)
					}
				}
		}
		.sheet(item: $shell.asking) { fields in
			PasswordSheet(shell: shell, fields: fields)
		}
		.sheet(isPresented: $settings) { SettingsView() }
		.onAppear(perform: showAtStart)
		.alert(
			shell.alert ?? "", isPresented: Binding(get: { shell.alert != nil }, set: { if !$0 { shell.alert = nil } })
		) {
			Button(T("OK")) { shell.alert = nil }
		}
		.confirmationDialog(
			T("Delete {names}?", ["names": deleting.joined(separator: ", ")]),
			isPresented: Binding(get: { !deleting.isEmpty }, set: { if !$0 { deleting = [] } }),
			titleVisibility: .visible
		) {
			Button(T("Delete"), role: .destructive) {
				shell.delete(deleting)
				deleting = []
			}
			Button(T("Cancel"), role: .cancel) { deleting = [] }
		}
	}

	@ViewBuilder var list: some View {
		let rows = List {
			if !shell.running.isEmpty {
				Section(T("Running")) {
					ForEach(shell.running, id: \.self) { name in
						Button {
							FRDPShellBridge.go(to: name)
						} label: {
							HStack {
								Image(systemName: "circle.fill").font(.caption2).foregroundStyle(.green)
									.accessibilityHidden(true)
								Text(name).foregroundStyle(.primary)
								Spacer()
							}
							.contentShape(Rectangle())
						}
						.buttonStyle(.plain)
						.swipeActions {
							Button(T("Disconnect"), role: .destructive) { FRDPShellBridge.end(name) }
						}
						.contextMenu {
							Button(T("Disconnect"), role: .destructive) { FRDPShellBridge.end(name) }
						}
					}
				}
			}
			ForEach(shown.filter { !shell.running.contains(shell.title($0)) }, id: \.self) { fields in
				Button {
					shell.connect(fields)
				} label: {
					VStack(alignment: .leading, spacing: 2) {
						Text(shell.title(fields)).foregroundStyle(.primary)
						Text(verbatim: "\(fields["host"] ?? ""):\(fields["port"] ?? "")")
							.font(.footnote).foregroundStyle(.secondary)
					}
					.frame(maxWidth: .infinity, alignment: .leading)
					.contentShape(Rectangle())
				}
				.buttonStyle(.plain)
				.swipeActions {
					Button(T("Delete"), role: .destructive) { deleting = [shell.title(fields)] }
				}
				.contextMenu {
					Button(T("Edit")) { path.append(.edit(fields)) }
					Button(T("Copy of this connection")) { shell.copy(fields) }
					Button(T("Delete"), role: .destructive) { deleting = [shell.title(fields)] }
				}
			}
			if shell.connections.isEmpty {
				Button(T("Empty connection")) { path.append(.new(FRDPShellBridge.emptyConnection())) }
			}
		}
		if shell.connections.count > 8 {
			rows.searchable(text: $search)
		} else {
			rows
		}
	}

	/* The screen shown at start in a test run (the simulator's screenshots): FRDP_SHELL_SHOW =
	 * edit:<name>, new, password:<name> or settings. Without it, the list. */
	func showAtStart() {
		guard let show = ProcessInfo.processInfo.environment["FRDP_SHELL_SHOW"], path.isEmpty else {
			return
		}
		let named = { (prefix: String) in
			shell.connections.first { "\(prefix):\(shell.title($0))" == show }
		}
		if show == "new" {
			path.append(.new(FRDPShellBridge.emptyConnection()))
		} else if show == "settings" {
			settings = true
		} else if let fields = named("edit") {
			path.append(.edit(fields))
		} else if let fields = named("password") {
			shell.asking = fields
		}
	}

	var newMenu: some View {
		Menu {
			Button(T("Empty connection")) { path.append(.new(FRDPShellBridge.emptyConnection())) }
			if !shell.connections.isEmpty {
				Menu(T("Copy of this connection")) {
					ForEach(shell.connections, id: \.self) { fields in
						Button(shell.title(fields)) {
							var copy = fields
							copy["name"] = FRDPShellBridge.copyName(of: shell.title(fields))
							path.append(.new(copy))
						}
					}
				}
			}
		} label: {
			Image(systemName: "plus")
		}
		.accessibilityLabel(T("New"))
	}
}

extension Dictionary: @retroactive Identifiable where Key == String, Value == String {
	public var id: String { (self["name"] ?? "") + "\u{1}" + (self["host"] ?? "") }
}

struct PasswordSheet: View {
	@ObservedObject var shell: Shell
	let fields: Fields
	@State private var password = ""
	@State private var remember = true
	@State private var error: String?
	@Environment(\.dismiss) private var dismiss

	var body: some View {
		let words = ["user": fields["user"] ?? "", "name": shell.title(fields)]
		NavigationStack {
			Form {
				Section {
					SecureField(T("Password"), text: $password)
						.textContentType(.password)
						.submitLabel(.go)
						.onSubmit(go)
					Toggle(T("Save it in the system keyring"), isOn: $remember)
				} header: {
					Text(
						shell.retry
							? T("The server did not accept the password for {user} on {name}.\nTry another one:", words)
							: T("Password for {user} on {name}", words)
					)
					.textCase(nil)
				}
			}
			.toolbar {
				ToolbarItem(placement: .cancellationAction) {
					Button(T("Cancel")) { dismiss() }
				}
				ToolbarItem(placement: .confirmationAction) {
					Button(T("Connect"), action: go)
				}
			}
			.alert(
				error ?? "", isPresented: Binding(get: { error != nil }, set: { if !$0 { error = nil } })
			) {
				Button(T("OK")) {
					error = nil
					start()
				}
			}
		}
		.onAppear { remember = fields["remember_password"] != "false" }
	}

	func go() {
		if remember {
			if let why = Keyring.store(password, for: fields) {
				error = T("The password was not saved.\n\n{error}", ["error": why])
				return
			}
		}
		start()
	}

	func start() {
		dismiss()
		shell.start(fields, password)
	}
}

/* The first connection to a server: its name and its certificate's SHA-256. The password waits
 * for the answer. No swipe closes it, so leaving it always is an answer. */
struct CertificateView: View {
	let server: String
	let sha256: String
	let answer: (Bool) -> Void

	/* 8 groups of 8 digits: what the eye can compare */
	var grouped: String {
		stride(from: 0, to: sha256.count, by: 8).map { i in
			String(sha256.dropFirst(i).prefix(8))
		}.joined(separator: " ")
	}

	var body: some View {
		NavigationStack {
			Form {
				Section {
					Text(server).font(.headline).textSelection(.enabled)
				} footer: {
					Text(
						T("This phone does not know this server yet. Compare the fingerprint with the one the server shows before you trust it.")
					)
				}
				Section(T("Fingerprint (SHA-256)")) {
					Text(grouped).font(.system(.body, design: .monospaced)).textSelection(.enabled)
				}
				Section {
					Button(T("Trust and remember")) { answer(true) }
				} footer: {
					Text(T("Your password was not sent."))
				}
			}
			.navigationTitle(T("Trust this server?"))
			.navigationBarTitleDisplayMode(.inline)
			.toolbar {
				ToolbarItem(placement: .cancellationAction) {
					Button(T("Cancel")) { answer(false) }
				}
			}
		}
	}
}

struct SettingsView: View {
	@Environment(\.dismiss) private var dismiss

	var version: String {
		let info = Bundle.main.infoDictionary
		return info?["CFBundleShortVersionString"] as? String ?? ""
	}

	var body: some View {
		NavigationStack {
			Form {
				Section {
					Button(T("Language")) {
						if let url = URL(string: UIApplication.openSettingsURLString) {
							UIApplication.shared.open(url)
						}
					}
				}
				Section(T("About")) {
					LabeledContent("FreeRDP", value: version)
				}
			}
			.navigationTitle(T("Settings"))
			.toolbar {
				ToolbarItem(placement: .confirmationAction) {
					Button(T("Close")) { dismiss() }
				}
			}
		}
	}
}

/* One connection's editor: the desktop's tabs as Form sections, only what the phone can do */
struct EditorView: View {
	@ObservedObject var shell: Shell
	let saved: Fields
	let isNew: Bool

	@State private var fields: Fields = [:]
	@State private var rows: [Fields] = []
	@State private var password = ""
	@State private var savedPassword = ""
	@State private var started = false
	@State private var leaving = false
	@State private var error: String?
	@Environment(\.dismiss) private var dismiss

	/* the field names the "Changed:" line shows, in the editor's order */
	static let labels: [(String, String)] = [
		("name", "Name"), ("host", "Host"), ("port", "Port"), ("user", "User"), ("domain", "Domain"),
		("remember_password", "Remember it in the system keyring"), ("pin", "Certificate"),
		("gfx_order", "Graphics codec"), ("stats", "Show live stats"), ("clipboard", "Clipboard"),
		("sound", "Play remote sound here"), ("microphone", "Microphone"), ("camera", "Camera"),
		("camera_lens", "Which camera"),
		("screens_on_server", "Screens on the server"), ("size", "Size of the remote desktop"),
		("text_size", "Text size"),
		("transport", "Transport"), ("log_level", "Log level"),
	]

	var current: Fields {
		var out = fields
		for (key, value) in FRDPShellBridge.codecFields(of: rows) {
			out[key] = value
		}
		return out
	}

	var changed: [String] {
		let now = current
		var out = Self.labels.filter { now[$0.0] ?? "" != saved[$0.0] ?? "" }.map { T($0.1) }
		if password != savedPassword {
			out.append(T("Password"))
		}
		return out
	}

	var title: String {
		let t = FRDPShellBridge.title(of: current)
		return t.isEmpty ? T("Empty connection") : t
	}

	func text(_ key: String) -> Binding<String> {
		Binding(get: { fields[key] ?? "" }, set: { fields[key] = $0 })
	}

	func flag(_ key: String) -> Binding<Bool> {
		Binding(get: { fields[key] == "true" }, set: { fields[key] = $0 ? "true" : "false" })
	}

	/* no choice is the first one */
	func lens(_ first: String) -> Binding<String> {
		Binding(
			get: { (fields["camera_lens"] ?? "").isEmpty ? first : fields["camera_lens"]! },
			set: { fields["camera_lens"] = ($0 == first) && (saved["camera_lens"] ?? "").isEmpty ? "" : $0 })
	}

	var pinIsGood: Bool {
		let pin = (fields["pin"] ?? "").filter { $0 != ":" && !$0.isWhitespace }
		return pin.isEmpty || (pin.count == 64 && pin.allSatisfy(\.isHexDigit))
	}

	var body: some View {
		Form {
			connection
			screen
			display
			devices
			advanced
			Section {
				Button(T("Connect")) { shell.connect(current) }
			} footer: {
				Text(status)
			}
		}
		.navigationTitle(title)
		.navigationBarTitleDisplayMode(.inline)
		.navigationBarBackButtonHidden(true)
		.toolbar {
			ToolbarItem(placement: .cancellationAction) {
				Button {
					if changed.isEmpty && !isNew {
						dismiss()
					} else {
						leaving = true
					}
				} label: {
					Image(systemName: "chevron.backward")
				}
				.accessibilityLabel(T("Saved connections"))
			}
			ToolbarItemGroup(placement: .confirmationAction) {
				Button(T("Reset"), action: reset).disabled(changed.isEmpty)
				Button(T("Save")) { _ = save() }.disabled(changed.isEmpty && !isNew)
			}
		}
		.confirmationDialog(
			isNew ? T("Save this new connection?") : T("Save the changes to {name}?", ["name": FRDPShellBridge.title(of: saved)]),
			isPresented: $leaving, titleVisibility: .visible
		) {
			Button(T("Save")) { _ = save() }
			Button(T("Discard"), role: .destructive) { dismiss() }
			Button(T("Cancel"), role: .cancel) {}
		} message: {
			if !changed.isEmpty {
				Text(T("Changed: {fields}", ["fields": changed.joined(separator: ", ")]))
			}
		}
		.alert(
			error ?? "", isPresented: Binding(get: { error != nil }, set: { if !$0 { error = nil } })
		) {
			Button(T("OK")) { error = nil }
		}
		.onAppear {
			if !started {
				started = true
				reset()
			}
		}
	}

	var status: String {
		if isNew && changed.isEmpty {
			return T("Not saved yet")
		}
		switch changed.count {
			case 0:
				return ""
			case 1:
				return T("1 unsaved change")
			default:
				return T("{count} unsaved changes", ["count": String(changed.count)])
		}
	}

	/* a text field with its name before it, as iOS's own Settings shows one */
	func row(_ label: String, _ key: String) -> some View {
		LabeledContent(T(label)) {
			TextField(T(label), text: text(key)).multilineTextAlignment(.trailing)
		}
	}

	var connection: some View {
		Section(T("Connection")) {
			row("Name", "name")
			row("Host", "host")
				.keyboardType(.URL).textInputAutocapitalization(.never).autocorrectionDisabled()
			row("Port", "port").keyboardType(.numberPad)
			row("User", "user").textInputAutocapitalization(.never).autocorrectionDisabled()
			row("Domain", "domain").textInputAutocapitalization(.never).autocorrectionDisabled()
			LabeledContent(T("Password")) {
				HStack {
					SecureField(T("Password"), text: $password)
						.textContentType(.password).multilineTextAlignment(.trailing)
					Button(T("Forget")) {
						Keyring.forget(saved)
						password = ""
						savedPassword = ""
					}
					.buttonStyle(.borderless)
					.disabled(savedPassword.isEmpty && password.isEmpty)
				}
			}
			Toggle(T("Remember it in the system keyring"), isOn: flag("remember_password"))
			VStack(alignment: .leading) {
				Text(T("Certificate"))
				HStack {
					TextField(
						T("The server's certificate SHA-256 (optional)"), text: text("pin"), axis: .vertical
					)
					.font(.footnote.monospaced())
					.textInputAutocapitalization(.never).autocorrectionDisabled()
					Button(T("Forget")) { fields["pin"] = "" }
						.buttonStyle(.borderless)
						.disabled((fields["pin"] ?? "").isEmpty)
				}
				if !pinIsGood {
					Text(T("Not a SHA-256: it takes 64 hex digits")).font(.footnote).foregroundStyle(.red)
				}
			}
		}
	}

	/* how the remote desktop's screen is made; the phone itself always shows it full screen */
	var screen: some View {
		let pad = UIDevice.current.userInterfaceIdiom == .pad
		return Section {
			Picker(T("Screens on the server"), selection: text("screens_on_server")) {
				Text(T("Auto")).tag("auto")
				Text(T("Make new screens")).tag("make")
				Text(T("Keep the server's")).tag("keep")
			}
			if fields["screens_on_server"] == "make" {
				Text(
					T("Extra screens are removed. Their windows move to the screens that stay, and don't move back.")
				)
				.font(.footnote).foregroundStyle(.secondary)
			}
			Picker(T("Size of the remote desktop"), selection: text("size")) {
				Text(pad ? T("This iPad's shape") : T("This phone's shape")).tag("phone")
				ForEach(["1280x720", "1600x900", "1920x1080"], id: \.self) { size in
					Text(size).tag(size)
				}
			}
			if fields["size"] == "phone" {
				Picker(T("Text size"), selection: text("text_size")) {
					Text(T("Large")).tag("large")
					Text(T("Medium")).tag("medium")
					Text(T("Small")).tag("small")
				}
			}
		} header: {
			Text(T("Screen"))
		} footer: {
			Text(
				pad
					? T("The picture always fills the iPad's screen; there is no window.")
					: T("The picture always fills the phone's screen; there is no window."))
		}
	}

	var display: some View {
		Section {
			ForEach(rows.indices, id: \.self) { i in
				HStack {
					Toggle(
						rows[i]["name"] ?? "",
						isOn: Binding(
							get: { rows[i]["on"] == "true" }, set: { rows[i]["on"] = $0 ? "true" : "false" })
					)
					Button {
						rows.swapAt(i, i - 1)
					} label: {
						Image(systemName: "arrow.up")
					}
					.buttonStyle(.borderless).disabled(i == 0)
					.accessibilityLabel(T("Earlier"))
					Button {
						rows.swapAt(i, i + 1)
					} label: {
						Image(systemName: "arrow.down")
					}
					.buttonStyle(.borderless).disabled(i == rows.count - 1)
					.accessibilityLabel(T("Later"))
				}
			}
			Button(T("Default order")) { rows = FRDPShellBridge.defaultCodecRows() }
			if !rows.contains(where: { $0["on"] == "true" }) {
				Text(T("No codec is ticked: tick at least one, or choose Default order."))
					.font(.footnote).foregroundStyle(.red)
			}
			if rows.filter({ $0["on"] == "true" && ($0["form"] ?? "").hasPrefix("hevc:") }).count > 1 {
				Text(T("Only the first ticked HEVC form is offered to the server."))
					.font(.footnote).foregroundStyle(.secondary)
			}
			Toggle(T("Show live stats"), isOn: flag("stats"))
		} header: {
			Text(T("Graphics codec"))
		} footer: {
			Text(
				T("The client offers the ticked codecs in this order; the server picks the first it can send. 4:4:4 keeps coloured text sharp; 10-bit gives smoother gradients.")
			)
		}
	}

	var devices: some View {
		Section {
			Toggle(T("Clipboard"), isOn: flag("clipboard"))
			Toggle(T("Play remote sound here"), isOn: flag("sound"))
			Toggle(T("Microphone"), isOn: flag("microphone"))
			if FRDPShellBridge.hasCamera() {
				Toggle(T("Camera"), isOn: flag("camera"))
				let lenses = FRDPShellBridge.cameraLenses()
				if fields["camera"] == "true", lenses.count > 1, let first = lenses[0]["id"] {
					let chosen = lens(first)
					Picker(T("Which camera"), selection: chosen) {
						ForEach(lenses, id: \.self) { camera in
							Text(camera["name"] ?? "").tag(camera["id"] ?? "")
						}
						if !lenses.contains(where: { $0["id"] == chosen.wrappedValue }) {
							Text(T("Not connected")).tag(chosen.wrappedValue)
						}
					}
				}
			}
		} header: {
			Text(T("Devices"))
		} footer: {
			Text(T("An iPhone can't hand other USB devices to the server; use the desktop app for them."))
		}
	}

	var advanced: some View {
		let mode = fields["transport"] ?? "auto"
		let refusal = FRDPShellBridge.transportRefusal(mode)
		return Section {
			Picker(T("Transport"), selection: text("transport")) {
				ForEach(FRDPShellBridge.transportModes(), id: \.self) { m in
					Text(FRDPShellBridge.transportName(m)).tag(m)
				}
			}
			Text(FRDPShellBridge.transportHelp(mode)).font(.footnote).foregroundStyle(.secondary)
			if !refusal.isEmpty {
				Text(refusal).font(.footnote).foregroundStyle(.red)
			}
			Picker(T("Log level"), selection: text("log_level")) {
				ForEach(FRDPShellBridge.logLevels(), id: \.self) { level in
					Text(level).tag(level)
				}
			}
		} header: {
			Text(T("Advanced"))
		}
	}

	func reset() {
		fields = saved
		rows = FRDPShellBridge.codecRows(of: saved)
		savedPassword = isNew ? "" : (Keyring.password(saved) ?? "")
		password = savedPassword
	}

	/* true when it was saved */
	func save() -> Bool {
		let now = current
		if !pinIsGood {
			error = T("Not a SHA-256: it takes 64 hex digits")
			return false
		}
		if let why = FRDPShellBridge.save(now, replacing: isNew ? nil : FRDPShellBridge.title(of: saved)) {
			error = T(why)
			return false
		}
		if !isNew, FRDPShellBridge.keyringService(of: saved) != FRDPShellBridge.keyringService(of: now) {
			Keyring.forget(saved)
		}
		if now["remember_password"] == "true", !password.isEmpty {
			if let why = Keyring.store(password, for: now) {
				error = T("The password was not saved.\n\n{error}", ["error": why])
			}
		} else if now["remember_password"] != "true" {
			Keyring.forget(now)
		}
		shell.reload()
		dismiss()
		return true
	}
}

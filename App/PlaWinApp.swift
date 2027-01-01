import SwiftUI
import UniformTypeIdentifiers

@main
struct PlaWinApp: App {
    var body: some Scene {
        WindowGroup { ContainerList() }
    }
}

/// A container is a folder under Documents/Containers holding .exe files.
final class Store: ObservableObject {
    @Published var containers: [URL] = []
    let root = FileManager.default
        .urls(for: .documentDirectory, in: .userDomainMask)[0]
        .appendingPathComponent("Containers", isDirectory: true)

    init() {
        try? FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        reload()
    }

    func reload() { containers = list(root).filter { $0.hasDirectoryPath } }

    func list(_ dir: URL) -> [URL] {
        let items = (try? FileManager.default.contentsOfDirectory(
            at: dir, includingPropertiesForKeys: nil, options: .skipsHiddenFiles)) ?? []
        return items.sorted { $0.lastPathComponent < $1.lastPathComponent }
    }

    func create(_ name: String) {
        let clean = name.replacingOccurrences(of: "/", with: "-")
            .trimmingCharacters(in: .whitespaces)
        guard !clean.isEmpty, clean != ".", clean != ".." else { return }
        try? FileManager.default.createDirectory(
            at: root.appendingPathComponent(clean), withIntermediateDirectories: false)
        reload()
    }

    func delete(_ url: URL) {
        try? FileManager.default.removeItem(at: url)
        reload()
    }
}

struct ContainerList: View {
    @StateObject private var store = Store()
    @State private var adding = false
    @State private var name = ""

    var body: some View {
        NavigationStack {
            List {
                ForEach(store.containers, id: \.self) { url in
                    NavigationLink(url.lastPathComponent) {
                        ContainerView(store: store, dir: url)
                    }
                }
                .onDelete { $0.map { store.containers[$0] }.forEach(store.delete) }
            }
            .overlay {
                if store.containers.isEmpty { Text("+ ile bir konteyner oluştur") }
            }
            .navigationTitle("PlaWin")
            .toolbar {
                Button { name = ""; adding = true } label: { Image(systemName: "plus") }
            }
            .alert("Yeni konteyner", isPresented: $adding) {
                TextField("Ad", text: $name)
                Button("Oluştur") { store.create(name) }
                Button("Vazgeç", role: .cancel) {}
            }
        }
    }
}

struct ContainerView: View {
    let store: Store
    let dir: URL
    @State private var files: [URL] = []
    @State private var importing = false
    @State private var error: String?

    var body: some View {
        List {
            ForEach(files, id: \.self) { file in
                NavigationLink(file.lastPathComponent) { ConsoleView(exe: file) }
            }
            .onDelete { offsets in
                offsets.map { files[$0] }.forEach { try? FileManager.default.removeItem(at: $0) }
                files = store.list(dir)
            }
        }
        .navigationTitle(dir.lastPathComponent)
        .toolbar { Button("EXE ekle") { importing = true } }
        .onAppear { files = store.list(dir) }
        .fileImporter(isPresented: $importing, allowedContentTypes: [.data]) { result in
            do {
                let source = try result.get()
                let scoped = source.startAccessingSecurityScopedResource()
                defer { if scoped { source.stopAccessingSecurityScopedResource() } }
                let target = dir.appendingPathComponent(source.lastPathComponent)
                try? FileManager.default.removeItem(at: target)
                try FileManager.default.copyItem(at: source, to: target)
                files = store.list(dir)
            } catch {
                self.error = error.localizedDescription
            }
        }
        .alert("Eklenemedi", isPresented: Binding(
            get: { error != nil }, set: { if !$0 { error = nil } })) {
            Button("Tamam") {}
        } message: { Text(error ?? "") }
    }
}

struct ConsoleView: View {
    let exe: URL
    @State private var output = "Çalışıyor…"

    var body: some View {
        ScrollView {
            Text(output)
                .font(.system(.footnote, design: .monospaced))
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding()
        }
        .navigationTitle(exe.lastPathComponent)
        .task {
            let path = exe.path
            output = await Task.detached { run(path) }.value
        }
    }
}

private func run(_ path: String) -> String {
    var buffer = [CChar](repeating: 0, count: 65536)
    let code = plawin_run(path, &buffer, Int32(buffer.count))
    let bytes = buffer.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }
    return String(decoding: bytes, as: UTF8.self) + "\n[çıkış kodu \(code)]"
}

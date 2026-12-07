// sources/NovaPlugins.swift 的命令行版，输出格式与 novaplugin.py / novaplugin_check.cpp 一致，
// 供 nova-windows/nova/tests/plugins/run.sh 执行 Python / C++ / Swift 三端对拍。
import Foundation

@main
struct NovaPluginCheckCLI {
  static func main() {
    let args = Array(CommandLine.arguments.dropFirst())
    var syllables: [String: String]? = nil
    var base: NovaBaseChars? = nil
    var paths = [String]()

    var i = 0
    while i < args.count {
      if args[i] == "--quanpin", i + 1 < args.count {
        syllables = NovaPlugins.loadSyllables(URL(fileURLWithPath: args[i + 1]))
        i += 2
      } else if args[i] == "--base", i + 1 < args.count {
        if let data = try? Data(contentsOf: URL(fileURLWithPath: args[i + 1])) {
          base = NovaBaseChars(base: data)
        }
        i += 2
      } else {
        paths.append(args[i])
        i += 1
      }
    }

    var failed = 0
    for path in paths {
      let url = URL(fileURLWithPath: path)
      let (files, manifestText, readErrors) = NovaPlugins.readFolder(url)
      var errors = readErrors
      var warnings = [String]()
      var id = "?"
      var type = "?"
      if let manifestText {
        let check = NovaPluginCheck(
          files: files,
          manifestText: manifestText,
          folderName: url.lastPathComponent,
          syllables: syllables,
          base: base
        )
        errors.append(contentsOf: check.errors)
        warnings = check.warnings
        if let mid = check.manifest["id"], !mid.isEmpty { id = mid }
        if let mtype = check.manifest["type"], !mtype.isEmpty { type = mtype }
      } else {
        errors.append("没有 manifest.yaml")
      }
      print("\(errors.isEmpty ? "✓ " : "✗ ")\(path)（\(id)，\(type)）")
      for e in errors { print("    错误：\(e)") }
      for w in warnings { print("    提示：\(w)") }
      if !errors.isEmpty { failed += 1 }
    }

    exit(failed == 0 ? 0 : 1)
  }
}

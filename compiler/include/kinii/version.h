#pragma once

// Единственный источник версии KINII (D-4.3): команда `kinic version`
// и LSP serverInfo берут строку отсюда, а не из трёх разных мест.
// VS Code-расширение (vscode/kinii/package.json) не может включить
// C++-заголовок: его "version" сверяется с этим файлом вручную при
// релизе (см. CONTRIBUTING.md).
namespace kinii {

inline constexpr const char* kKiniiVersion = "1.0.0";

} // namespace kinii

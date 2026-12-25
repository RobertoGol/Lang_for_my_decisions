#pragma once
// Бэкенд ctos-bc: AST проекта -> бинарник .ctos v1.1 (docs/ctos-bc-spec.md).
// Подмножество v1 честное: неподдерживаемое — K3001, а не молчаливая заглушка.

#include "kinii/ast.h"
#include "kinii/diagnostic.h"

#include <string>
#include <vector>

namespace kinii {

// roots — корневые Stmt каждого файла в порядке загрузки (driver.order()).
// out_bytes — готовый бинарник (заголовок 20 байт + тело, CRC на месте).
// Возвращает false, если бэкенд отказался (диагностики уже в dg).
bool generate_ctos(const std::vector<const Stmt*>& roots, DiagnosticEngine& dg,
                   std::string& out_bytes);

} // namespace kinii

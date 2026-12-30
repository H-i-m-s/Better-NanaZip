# NanaZip

基于 7-Zip 的 Windows 压缩工具。此仓库是 NanaZip 6.5 定制版，主要改动为 XAML 界面、批量解压和密码管理。

## 代码与索引

- `NanaZip.UI.Modern/`：文件管理器和资源管理器右键扩展；`NanaZip.Modern/`：XAML 页面与控件。
- `NanaZip.Universal/`：压缩与解压执行程序；`NanaZip.Core/`：压缩内核；`NanaZip.Password/`：密码管理。

开工前查 `.local/代码索引/总索引.md` 和相关专题，以当前源码为准。`.local/` 不进 Git，需显式指定路径，不要当作缓存清理。缺少索引时按上面的模块定位。

**索引维护**：收尾时核对相关条目。功能、入口、模块职责、调用关系或关键约束变化时更新专题，导航变化时更新总索引。发现过时内容一并纠正；不影响索引的改动无需更新。只写当前实现，不记过程、待办或历史。

## 本机构建

仅在用户明确要求时构建。以下脚本会强制关闭 NanaZip 进程，先确认没有任务在运行。使用 VS 2022（C++ 桌面开发、Windows SDK），在仓库根目录用 PowerShell 执行：

| 用途 | 命令 |
| --- | --- |
| 仅增量编译（Release x64） | `.\build\步骤\01-编译.ps1 -Mode 增量` |
| 编译并更新本机测试目录 `.local/pkg91/x64/` | `.\build\构建发布.ps1 -Mode 替换` |
| 构建并签名 MSIX 安装包 | `.\build\构建发布.ps1 -Mode 构建 -Format msix` |

安装包输出到 `Output/发布/<版本>/`。传入 `-Version` 会改写包清单。其他格式和签名流程见 [构建流程与注意事项](build/构建流程与注意事项.md)。

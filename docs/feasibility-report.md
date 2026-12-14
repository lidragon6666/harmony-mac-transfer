# Mate 90 Pro ↔ Mac 文件互传：只写 Mac 软件的可行性报告（v2）

日期：2026-12-14  
需求修正：**只写电脑端软件，不写手机应用**，形态参考 MacDroid（安卓版管理器）。  
结论：**可行，且比双端方案更简单。主路线是 USB + MTP，手机系统自带服务端，Mac 端写 MTP 客户端即可。**

## 1. MacDroid 的原理，正好能平移到鸿蒙

MacDroid 不需要在安卓手机上装任何东西，它靠的是安卓系统自带的三个通道：MTP（USB 文件传输模式）、ADB（USB 调试）、Wi-Fi（本质是无线 ADB 调试）。macOS 本身不支持 MTP，所以 MacDroid 的价值就是在 Mac 上实现 MTP/ADB 客户端，再套一个 Finder 式界面。

鸿蒙这边对应物齐全：

| 安卓（MacDroid 用） | 鸿蒙对应 | 手机端要做什么 |
|---|---|---|
| MTP 文件传输模式 | USB 连接方式选「传输文件/传输照片」，系统内置 MTP 服务端 | 插线后点一下模式，无需开发者模式 |
| ADB 调试 | hdc（HarmonyOS Device Connector），官方调试桥，支持 file send/recv、shell | 开开发者模式 + USB 调试，首次授权 |
| 无线 ADB | hdc 无线调试（tconn IP:端口） | 同上，同一局域网 |

依据：HarmonyOS NEXT 自 5.0.0.123 起支持 USB 连接电脑传输文件和图片，Mate 90 Pro 的 HarmonyOS 7 自然包含；华为官方文档确认 HarmonyOS 5+ 手机插线后可选「传输文件/传输照片」，电脑端可见手机目录。hdc 官方文档确认其支持 macOS 运行、file send/recv 文件传输。

## 2. 两条通道的取舍

### 通道 A：MTP（主路线，普通用户模式）
- 优点：不用开开发者模式、不用装手机应用，插线选「传输文件」即可；协议是公开标准（PTP/MTP over USB bulk 端点），Mac 端用 libusb + 自写 MTP 协议栈（C++）实现，或先用 libmtp 验证。
- 已知怪癖（华为官方文档，鸿蒙电脑实测口径）：「传输文件」模式不显示图库目录，「传输照片」模式只显示图库且只传图片/视频、不能建文件夹。也就是说照片和普通文件可能要分两次、切两种模式传——这是手机端 MTP 服务端的呈现策略，Mac 端软件无法绕过，只能在界面上做好引导。Mate 90 Pro 上是否完全一致，需真机验证。
- MTP 协议本身的毛病：单会话串行、目录枚举慢、个别大文件/中文名兼容问题，OpenMTP 等成熟实现都踩过；但都有成熟对策（按目录懒加载、GetObjectPropList 批量取属性、断开重连恢复）。
- 速度：USB 3.1 Gen 1 物理上限 5 Gbps（需 USB 3 数据线，标配线只有 USB 2.0）；MTP 实际速度看手机服务端实现，成熟 MTP 客户端在高端机可达 100 MB/s 量级，本机实测为准。

### 通道 B：hdc（进阶模式，相当于 MacDroid 的 ADB 模式）
- 优点：能 shell 浏览目录、file send/recv 直传、mediatool 可导出图库媒体（补上 MTP 传输文件模式看不到图库的短板）；支持无线连接（tconn），这是唯一不装手机应用的无线方案。
- 代价：必须开开发者模式 + USB 调试，安全敏感；hdc 是华为 SDK 工具，随 DevEco Studio / Command Line Tools 分发，**能否把 hdc 二进制打包进自己的软件再分发，许可不明确**——个人自用可调用本机已装的 hdc，若要发布则需先核许可或自己实现 hdc 协议（工作量大）。
- 可达目录范围（公共目录、下载、文档等）需真机验证，shell 权限不是 root。

### 不做的
- Finder 挂载成磁盘（MacDroid 的招牌）：要靠 macFUSE/FSKit 把 MTP 映射成文件系统，MTP 的串行与无随机写特性会让挂载体验打折。第一版做双栏文件管理器（左 Mac、右手机，拖拽互传，同 OpenMTP），挂载作为后续增强。
- 无线 MTP：不存在。无线只有 hdc 无线调试一条路。

## 3. Mac 端软件架构（C++）

- 核心层（C++）：libusb 枚举/打开设备 → MTP 会话（GetDeviceInfo、存储列表、对象枚举、属性批量获取、GetObject/SendObject、删除/建目录/重命名）→ 任务队列（进度、取消、冲突处理、失败重试）。
- hdc 通道（可选模块）：子进程调用本机 hdc，解析输出；与 MTP 共用同一套文件浏览/传输抽象。
- 界面层：Qt（与 C++ 同语言、双栏拖拽成熟）或 SwiftUI 调 C++ 核心。个人自用推荐 Qt，一套代码以后还能出 Windows 版。
- 注意 macOS 独占问题：照片/图像捕捉等系统应用可能抢占 MTP 接口，需检测并提示关闭；应用需签名才能顺畅分发，自用可本地签名。

## 4. 先验证，再开发（半天能测完）

在写任何代码之前，用现成工具验证 Mate 90 Pro 的 MTP 服务端行为：

1. Mac 装 OpenMTP（免费开源）或 MacDroid 试用版，手机插线选「传输文件」，看能否识别、目录结构长什么样、图库是否被隐藏。
2. 切「传输照片」模式，确认图库可见范围。
3. 传一个 1 GB 以上文件双向测速；试中文文件名、深层目录、大量小文件枚举速度。
4. （可选）开 USB 调试，Mac 上用 DevEco 自带 hdc 跑 `list targets`、`shell ls`、`file send/recv`、`mediatool query`，确认可达目录与图库导出。

验证通过后开发顺序：C++ MTP 核心命令行版（ls/get/put）→ Qt 双栏界面 → hdc 通道 → Finder 挂载（可选）。

## 5. 与 v1 双端方案对比

| | v1 双端应用（Wi-Fi） | v2 只写 Mac（USB MTP/hdc） |
|---|---|---|
| 手机端 | 要装自研应用、签名 | 零安装，最多开 USB 调试 |
| 连接 | 无线局域网 | 有线为主，无线仅 hdc 调试 |
| 文件范围 | 选择器点选，不能整盘浏览 | MTP 呈现的公共目录，可整目录浏览拷贝 |
| 开发量 | 双端 + 协议 + 配对加密 | 单端，协议现成 |
| 上限 | 体验可做得像隔空投送 | 受 MTP 服务端策略限制（图库分模式） |

结论：v2 更符合"像 MacDroid 一样"的诉求，开发量小一半以上，建议以 v2 为主线；v1 的无线方案留作以后想要隔空投送体验时再说。

## 参考

- MacDroid MTP 模式说明 https://www.macdroid.app/mtp-mode-android/
- 华为官网：鸿蒙电脑与手机有线连接传数据（HarmonyOS 5+ 传输文件/照片模式差异）https://consumer.huawei.com/cn/support/content/zh-cn16050529/
- 华为官网：通过数据线连接个人电脑传输文件 https://consumer.huawei.com/cn/support/content/zh-cn16059258/
- 华为开发者：hdc 工具（文件传输命令）https://developer.huawei.com/consumer/cn/doc/doccenter-capabilities/hdc
- 华为开发者：mediatool 媒体库资源访问 https://developer.huawei.com/consumer/cn/doc/doccenter-capabilities/mediatool
- OpenMTP（开源 MTP 客户端，Kalam 内核）https://github.com/ganeshrvel/openmtp

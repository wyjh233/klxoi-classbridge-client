# 考拉熊电子教室客户端（KoalaTeaching Client）

基于 [Veyon](https://github.com/veyon/veyon)（v4.11.4）构建与扩展的电子教室桌面客户端及通信协议实现。

## 目录结构

- `client/`：桌面客户端源码（Rust 网络/OIDC/HTTPS 在线更新核心 + Qt6/C++ 界面与 Veyon 插件适配 + Windows NSIS 打包脚本）。
- `protocol/`：客户端与中继通信的协议及 Protobuf 定义。
- `tests/`：Windows 安装包兼容性、在线更新清单生成与资源编译测试。
- `VERSION`：客户端版本号（SemVer）。

## 初始化子模块

```bash
git submodule update --init --depth 1 client/veyon
```

## 本地测试

```bash
cargo test --locked
python3 -m unittest discover -s tests -p '*_test.py' -v
```

## 开源许可证

本客户端与协议仓库依据 **GNU General Public License v2.0 (GPLv2)** 开源发布，完整许可证文本见根目录 [LICENSE](LICENSE)。
第三方开源组件说明见 `client/resources/THIRD-PARTY-NOTICES.txt`。

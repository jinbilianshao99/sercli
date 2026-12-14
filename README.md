# sercli

在 Linux 终端里**找串口、看数据、发指令、解协议**。一个 C++17 可执行文件，用系统的 POSIX termios 和随源码附带的 nlohmann/json 3.12.0；备好工具链后，构建无需联网。

## 先跑通，不用接设备

**有解压好的 Linux 程序包**：在包含 `bin/` 和 `share/` 的目录里运行：

```sh
./bin/sercli --version
./bin/sercli self-test
./bin/sercli decode share/sercli/examples/proto_spo2.json share/sercli/examples/capture.hex --once --json
```

**有源码**：在有 `CMakeLists.txt` 的目录里运行（需要 CMake ≥ 3.16 和 C++17 编译器）：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
./build/sercli self-test
./build/sercli decode examples/proto_spo2.json examples/capture.hex --once --json
```

自检用本机伪终端，需要能访问 `/dev/ptmx` 和写入临时目录。没有伪终端也可以直接跑最后一条**离线回放**：看到 `"checksum_ok":true` 和 `"spo2":98` 就说明示例解码成功。这不代表真实串口已连接。

## 接上设备，先听再发

以下以 `sercli` 表示程序。没安装到 PATH 时，把它换成上面的 `./bin/sercli` 或 `./build/sercli`。包内示例在 `share/sercli/examples/`，源码示例在 `examples/`。

```sh
sercli ports
```

`ports` 只列候选路径，不打开端口。核对设备后再监听，下面假设是 `/dev/ttyUSB0`。**115200、8N1、无流控是工具默认值，不是所有设备的参数。** 如果设备要求 9600，就加 `-b 9600`。

```sh
sercli listen ttyUSB0
```

收到数据会出现 `RX` 及十六进制、ASCII 对照。设备不主动上报时，安静等候是正常的。按 **Ctrl-C** 退出监听，释放串口。仅对你有权操作且确认支持 AT 指令的设备，才运行下面的示例：

```sh
sercli send ttyUSB0 AT --eol crlf --expect OK
```

这条命令发送 `41 54 0D 0A`，最多等 1000 ms 确认响应中有 `OK`。如果只写 `sercli send ttyUSB0 AT`，默认只发送 `41 54`，**不会自动补换行或读取回复**；看到 `TX` 不等于设备已执行。

## 1.2.0 快捷写法与原命令

| 想做什么 | 快捷写法 | 原写法仍可用 |
|---|---|---|
| 查发送帮助 | `sercli help send` | `sercli send --help` |
| 监听 | `sercli listen ttyUSB0` | `sercli listen -d /dev/ttyUSB0` |
| 发原样文本 | `sercli send ttyUSB0 AT` | `sercli -d /dev/ttyUSB0 -t AT` |
| 发十六进制字节 | `sercli send ttyUSB0 --hex '41 54'` | `sercli send -d /dev/ttyUSB0 --hex '41 54'` |
| 从文件解码 | `sercli decode P H.hex` | `sercli decode --proto P --from-hex-file H.hex` |

把 `P` 换为协议 JSON 路径，`H.hex` 换为纯十六进制文件路径。文件名以小写 `.hex` 或 `.bin` 结尾时可用上述简写，否则需显式说明格式。位置参数紧跟子命令；`-d` 的值仍应写实际设备路径。需要发送像选项一样的文本时，写 `--text=--json`。

遇到端口打不开、没有 RX 或校验不符，先看[使用手册 · 常见问题](使用手册.md#13-注意事项与常见问题)。要把一串参数变成一个常用指令，见[Profile](使用手册.md#9-profile-配置文件--profile)。协议、抓包回放和退出码见[完整手册](使用手册.md)。

## 开发、打包与交叉编译

```sh
(cd build && ctest --output-on-failure)
cpack --config build/CPackConfig.cmake -B release/v1.2.0
```

本机构建会注册内置自检，额外测试的要求见[测试](使用手册.md#14-测试)。工具链须含目标 C++ 标准库及 Linux sysroot。默认动态链接，部署时请匹配板端 libc 和 libstdc++。ARMv7 hard-float、AArch64 各用独立构建目录，命令见[构建与安装](使用手册.md#2-构建安装与交叉编译)。

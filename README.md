# sercli

面向 Linux 串口联调与 CI 的 C++17 命令行工具。单一可执行文件，使用 POSIX termios 和项目内附的 nlohmann/json 3.12.0，无需联网获取构建依赖。

## 发布包

当前版本为 **1.1.0**。提供 Linux x86_64、ARMv7 hard-float 和 AArch64 的 `.tar.gz` 包。解压后，`bin/sercli --version` 查看版本，`bin/sercli self-test` 运行 9 组内置检查。包内还包含使用手册、协议、Profile 和回放样本。

```sh
bin/sercli decode --proto share/sercli/examples/proto_spo2.json \
  --from-hex-file share/sercli/examples/capture.hex --once --json
```

## 构建与验证

在工程根目录执行：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/sercli self-test
ctest --test-dir build --output-on-failure
./build/sercli decode --proto examples/proto_spo2.json --from-hex-file examples/capture.hex --once --json --raw-hex
```

示例应输出一条 JSON，字段为血氧 98、心率 75、PI 3.5、状态 NORMAL，且 checksum_ok 为 true。LEN=7 包括六字节载荷和一字节校验，因此总长为 LEN+4。SUM8 从 CMD 累加到载荷末尾，低八位为 0x58。

安装目标工具链后分别配置独立构建目录：

```sh
cmake -S . -B build-arm -DCMAKE_TOOLCHAIN_FILE=cmake/arm-linux-gnueabihf.cmake -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build-arm -j
cmake -S . -B build-arm64 -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux-gnu.cmake -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build-arm64 -j
```

工具链须含目标 C++ 标准库及 Linux sysroot。默认动态链接，部署时应使用与板端 libc 和 libstdc++ 匹配的工具链。内置 `sercli self-test` 可在 Linux 目标上直接运行，需要可用的 `/dev/ptmx` 和可写的临时目录，无需 Python 或外部样本。CTest 在本机构建中注册自检，检测到 Python 3 时再注册三套 CLI 测试。完整用法见[使用手册](使用手册.md)。

构建后用 `cpack --config build/CPackConfig.cmake -B release/v1.1.0` 打包。交叉构建时将 `build` 替换成对应构建目录。

## 收发与监听

直接运行 `sercli` 可查看命令总览与示例。用 `sercli send --help`、`sercli listen --help` 或 `sercli decode --help` 查看对应命令的参数。

```sh
./build/sercli -d /dev/ttyUSB0 -t 'AT+VER' --eol crlf
./build/sercli send -d /dev/ttyS1 -b 9600 --hex '01 03 00 00 00 02' --crc crc16-modbus --timeout 500 --read-hex
./build/sercli send --profile examples/profile_health.json -d /dev/ttyUSB0 --cmd get_version
./build/sercli listen -d /dev/ttyUSB0 --timestamp --log raw_uart.log
./build/sercli decode -d /dev/ttyS2 --proto examples/proto_spo2.json --once --timeout 1000 --json
```

- 在线模式通过 -d/--device 或 profile 指定设备。默认 115200、8N1、无流控。-b/--baud 接受平台 termios 定义的标准速率，-f/--format 支持 5–8 数据位、N/E/O 校验、1/2 停止位。--flow 支持 none、rtscts、xonxoff。二进制透明传输用 none。
- send 的 -t/--text、--hex、--file、--stdin 四选一。文本支持反斜线转义（\r、\n、\t、\xHH、\\）。先拼接 --eol（none/lf/cr/crlf），再对全部发送字节计算 --crc（none/sum8/xor/crc8/crc16-modbus）。CRC8 使用多项式 0x07、初值 0、不反射、无最终异或；Modbus 初值 0xFFFF，低字节先发。
- 普通 send 写完即退。显式 --timeout、profile 超时、--read-hex、--until 或断言启用响应读取，默认等待上限 1000 ms。--timeout 0 只发送，与断言及结束符互斥。--until 接受转义文本或 hex: 前缀，输出到首次结束符为止。未设结束符时，所有断言满足即返回；没有断言则收集到期限。--expect 与 --expect-hex 可同时使用。
- 终端每条收发记录显示 TX 或 RX、字节数和显示格式。Hex 按 16 字节分行，左侧偏移从当前记录的首字节开始。listen 默认附带 ASCII 对照，--read-hex 可仅显示 Hex。send 的文本回包将控制字节显示为转义形式，例如 `\r\n`。
- 默认显示本地毫秒时间戳，--no-timestamp 可关闭。--json 输出 JSON Lines，收发记录包含 event 和无空格的 raw_hex。--log PATH 默认追加 JSON Lines。加上 --log-format text 可将日志保存为便于阅读的终端版式，两种格式均逐条刷新。日志和 profile 均按显式路径启用。
- Profile 见 examples/profile_health.json。CLI > 命名指令 > 项目默认值 > 内置值。CLI 指定新载荷时会替换命名指令的载荷。Ctrl-C 或 SIGTERM 结束在线监听，正常析构恢复串口设置。

## 协议描述与回放

examples/proto_spo2.json 展示长度字段、校验、命令分发、端序、比例、单位和枚举。--from-bin-file 接受原始二进制；--from-hex-file 接受十六进制数字及空白。两者均流式读取。在线连续解析默认一直监听；显式设置超时后按成功帧重置期限。--once 在首个校验有效的已解析帧后退出，离线文件耗尽仍未得到有效帧则返回 3。

定长单消息配置示例：

```json
{"name":"TEMPERATURE","endian":"big","framing":{"sync_bytes":["A5"],"fixed_length":3},"fields":[{"name":"temperature","type":"i16","offset":1,"scale":0.1,"unit":"°C"}]}
```

变长帧总长为无符号 length_field 加 add_bytes。offset 从帧头起算，size 为 1–4 字节。max_frame_len 默认 4096。同步头可省略，错误长度会滑过一个字节重新匹配。checksum 可省略；start_offset 和 end_offset 均包含端点，负偏移从帧尾倒数。check_offset 指定存储校验的位置。on_fail 取 warn（输出失败记录）、drop（丢弃）或 err（退出 4）。

dispatch 按 offset、size 和可选 endian 读取命令码，messages 的键可为十六进制或十进制字符串。未匹配时采用 default，缺少 default 则跳过。单消息直接使用顶层 fields。支持 u8/i8/u16/i16/u32/i32/f32（IEEE 754）、bytes 和 ascii。字段可覆盖全局端序（默认 little）。字符串和字节字段的正 length 为长度，负 length 表示结束位置为帧长加该值（不含结束位置）。整数枚举按原始十进制值匹配；数值换算为 raw × scale + bias。整数 hex/bin 显示保留位模式，JSON 保留数值；枚举输出标签。--raw-hex 附加完整帧。

## 退出码

|码|含义|
|---|---|
|0|执行成功或信号结束监听|
|1|参数、配置、输入编码、字段边界错误或内置自检失败|
|2|设备打开、互斥、文件或串口 I/O 失败|
|3|等待响应、结束符或有效帧超时|
|4|收到响应但断言失败，或校验失败策略为 err|

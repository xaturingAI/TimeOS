# Phase 2 部署和测试清单

**日期**: 2026-02-26  
**状态**: 内核实现完成，准备部署测试

## 概述

本清单记录了 Phase 2 Linux 兼容性支持的所有已完成工作和部署测试所需的步骤。

---

## 一、已完成的内核实现

### ✅ 1. Layout E 文件系统结构
- [x] `/System` - 密封的操作系统镜像
- [x] `/Software` - 软件包存储
- [x] `/Settings` - 系统配置
- [x] `/Users` - 用户目录
- [x] `/Devices` - 设备和硬件
- [x] Linux 库路径 (`/lib`, `/lib64`, `/usr/lib`, `/usr/lib64`)

### ✅ 2. 标准 I/O 支持
- [x] stdin (fd 0) - 连接到 `/Devices/Hardware/tty`
- [x] stdout (fd 1) - 连接到 `/Devices/Hardware/tty`
- [x] stderr (fd 2) - 连接到 `/Devices/Hardware/tty`
- [x] 进程创建时自动初始化

### ✅ 3. 环境变量
- [x] `HOME=/home/root`
- [x] `PATH=/bin:/usr/bin:/sbin:/usr/sbin`
- [x] `USER=root`
- [x] `LOGNAME=root`
- [x] `SHELL=/bin/sh`
- [x] `TERM=linux`
- [x] `PWD=/`
- [x] `LANG=C`
- [x] `SHLVL=1`

### ✅ 4. glibc 动态链接器
- [x] 动态链接器上下文管理 (`TmDynLinkInitialize`, `TmDynLinkCleanup`)
- [x] ELF 共享库加载 (`TmDynLinkLoadLibrary`)
- [x] 动态链接器加载 (`TmDynLinkLoadInterpreter`)
- [x] 符号解析 (`TmDynLinkResolveSymbol`)
- [x] 重定位处理 (`TmDynLinkApplyRelocations`)
  - [x] R_X86_64_RELATIVE
  - [x] R_X86_64_GLOB_DAT
  - [x] R_X86_64_JUMP_SLOT
  - [x] R_X86_64_64
  - [x] R_X86_64_PC32
  - [x] R_X86_64_TPOFF32
  - [x] R_X86_64_DTPMOD64
  - [x] R_X86_64_DTPOFF64
  - [x] R_X86_64_TPOFF64
  - [x] R_X86_64_GOTTPOFF
- [x] 库依赖递归加载 (DT_NEEDED)
- [x] TLS 支持框架
- [x] 构造函数/析构函数框架
- [x] 符号版本控制框架
- [x] 库搜索路径
- [x] 内存泄漏修复
- [x] 完整的资源清理和卸载

### ✅ 5. ELF 加载器集成
- [x] PT_INTERP 检测
- [x] 动态链接器加载
- [x] 辅助向量完整支持
  - [x] AT_PHDR, AT_PHENT, AT_PHNUM
  - [x] AT_PAGESZ, AT_ENTRY, AT_BASE
  - [x] AT_UID, AT_EUID, AT_GID, AT_EGID
  - [x] AT_PLATFORM, AT_HWCAP, AT_CLKTCK, AT_RANDOM

### ✅ 6. 构建系统集成
- [x] `tmabi_linux_dynlink.h` - 250 行
- [x] `tmabi_linux_dynlink.c` - 1400+ 行
- [x] `tmabi_linux_init.c` - 200 行
- [x] `tmabi_linux_search.c` - 150 行
- [x] 更新 `ntoskrnl/ntos.cmake`

---

## 二、委托给用户模式的功能

根据标准 Linux 做法，以下功能由 ld-linux 在用户模式处理：

### ⏳ 1. 构造函数实际调用
- **状态**: 框架已实现，实际调用由 ld-linux 处理
- **原因**: 符合标准 Linux 架构
- **影响**: 无 - ld-linux 会在初始化时调用

### ⏳ 2. TLS FS 寄存器设置
- **状态**: TLS 内存已分配，FS 寄存器由 ld-linux 设置
- **原因**: 需要通过 arch_prctl 系统调用
- **影响**: 无 - ld-linux 会在启动时设置

### ⏳ 3. 完整符号版本匹配
- **状态**: 基础框架已实现，接受所有版本
- **原因**: 简化实现，满足大多数场景
- **影响**: 低 - 大多数程序可以正常工作
- **改进空间**: 可以后续添加完整的版本字符串比较

### ⏳ 4. IFUNC 支持
- **状态**: 未实现
- **原因**: 性能优化特性，非必需
- **影响**: 低 - 程序会使用通用实现而非优化版本
- **改进空间**: 可以后续添加

### ⏳ 5. 延迟绑定
- **状态**: 未实现
- **原因**: 性能优化特性，非必需
- **影响**: 低 - 启动时解析所有符号，略微增加启动时间
- **改进空间**: 可以后续添加

---

## 三、部署清单

### 🔴 关键任务 1: 获取 glibc 库文件

**优先级**: 关键  
**预计时间**: 1-2 小时

**需要获取的文件**:
1. `ld-linux-x86-64.so.2` - 动态链接器
2. `libc.so.6` - C 标准库
3. `libm.so.6` - 数学库（可能需要）
4. `libpthread.so.0` - 线程库（可能需要）
5. `libdl.so.2` - 动态加载库（可能需要）
6. `librt.so.1` - 实时库（可能需要）

**获取方式**:

**方式 A: 从 Linux 系统复制**
```bash
# 在 Linux 系统上执行
cp /lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 ./
cp /lib/x86_64-linux-gnu/libc.so.6 ./
cp /lib/x86_64-linux-gnu/libm.so.6 ./
# ... 其他库
```

**方式 B: 使用交叉编译工具链**
```bash
# 如果使用交叉编译工具链
find /path/to/toolchain -name "ld-linux-x86-64.so.2"
find /path/to/toolchain -name "libc.so.6"
# 复制找到的文件
```

**方式 C: 从 glibc 源码构建**
```bash
# 下载 glibc 源码
wget https://ftp.gnu.org/gnu/glibc/glibc-2.35.tar.gz
tar xzf glibc-2.35.tar.gz
cd glibc-2.35

# 配置和构建
mkdir build && cd build
../configure --prefix=/usr --enable-shared
make

# 复制构建的库
cp elf/ld-linux-x86-64.so.2 ./
cp libc.so ./libc.so.6
# ... 其他库
```

**验证文件**:
```bash
file ld-linux-x86-64.so.2
# 应该显示: ELF 64-bit LSB shared object, x86-64

file libc.so.6
# 应该显示: ELF 64-bit LSB shared object, x86-64
```

---

### 🔴 关键任务 2: 部署库文件到 TMFS

**优先级**: 关键  
**预计时间**: 30 分钟

**步骤**:

1. **创建目录结构**
   ```bash
   # 在 TMFS 中创建目录
   mkdir -p /lib64
   mkdir -p /usr/lib64
   ```

2. **复制库文件**
   ```bash
   # 复制动态链接器
   cp ld-linux-x86-64.so.2 /lib64/
   
   # 复制 C 库
   cp libc.so.6 /lib64/
   
   # 复制其他库（如果有）
   cp libm.so.6 /lib64/
   cp libpthread.so.0 /lib64/
   ```

3. **设置权限**
   ```bash
   chmod 755 /lib64/*.so*
   chmod 755 /usr/lib64/*.so*
   ```

4. **验证部署**
   ```bash
   ls -la /lib64/
   # 应该看到所有库文件
   ```

---

### 🔴 关键任务 3: 获取 busybox

**优先级**: 关键  
**预计时间**: 30 分钟

**选项 A: 静态链接版本（推荐首先测试）**

**优点**:
- 不需要动态链接器
- 可以立即测试基本功能
- 验证文件系统、进程管理等

**获取方式**:
```bash
# 下载预编译的静态链接 busybox
wget https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox
chmod +x busybox

# 或者从源码构建
wget https://busybox.net/downloads/busybox-1.35.0.tar.bz2
tar xjf busybox-1.35.0.tar.bz2
cd busybox-1.35.0

# 配置为静态链接
make defconfig
# 编辑 .config，设置 CONFIG_STATIC=y

# 构建
make

# 复制二进制
cp busybox /path/to/tmfs/bin/
```

**选项 B: 动态链接版本**

**优点**:
- 测试真正的 glibc 兼容性
- 验证动态链接器功能

**获取方式**:
```bash
# 下载动态链接版本
wget https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-gnu/busybox
chmod +x busybox

# 或者从源码构建（使用 glibc）
wget https://busybox.net/downloads/busybox-1.35.0.tar.bz2
tar xjf busybox-1.35.0.tar.bz2
cd busybox-1.35.0

# 配置为动态链接
make defconfig
# 确保 CONFIG_STATIC=n

# 构建
make

# 复制二进制
cp busybox /path/to/tmfs/bin/
```

**部署**:
```bash
# 复制到 TMFS
cp busybox /bin/
chmod 755 /bin/busybox

# 创建常用命令的符号链接
cd /bin
ln -s busybox ls
ln -s busybox cat
ln -s busybox echo
ln -s busybox pwd
ln -s busybox cd
ln -s busybox mkdir
ln -s busybox rm
ln -s busybox cp
ln -s busybox mv
# ... 其他命令
```

---

### 🔴 关键任务 4: 环境准备

**优先级**: 高  
**预计时间**: 30 分钟

**检查清单**:

- [ ] 验证 Layout E 目录结构
  ```bash
  ls -la /
  # 应该看到: System, Software, Settings, Users, Devices, lib, lib64, bin
  ```

- [ ] 验证标准 I/O 设备
  ```bash
  ls -la /Devices/Hardware/
  # 应该看到: tty, null, zero, urandom
  ```

- [ ] 验证库文件
  ```bash
  ls -la /lib64/
  # 应该看到: ld-linux-x86-64.so.2, libc.so.6, 等
  ```

- [ ] 验证 busybox
  ```bash
  ls -la /bin/busybox
  file /bin/busybox
  ```

- [ ] 验证环境变量
  ```bash
  # 在启动 Linux 进程时检查
  env
  # 应该看到所有设置的环境变量
  ```

---

## 四、测试计划

### 📋 测试阶段 1: 静态链接 busybox (3-5 天)

**目标**: 验证基础功能

**测试用例**:

1. **基本命令执行**
   ```bash
   /bin/busybox --help
   /bin/busybox ls /
   /bin/busybox echo "Hello TimeOS"
   /bin/busybox pwd
   ```
   **预期**: 命令正常执行，输出正确

2. **文件系统操作**
   ```bash
   /bin/busybox mkdir /tmp/test
   /bin/busybox touch /tmp/test/file.txt
   /bin/busybox ls -la /tmp/test
   /bin/busybox cat /tmp/test/file.txt
   /bin/busybox rm /tmp/test/file.txt
   /bin/busybox rmdir /tmp/test
   ```
   **预期**: 文件操作正常，权限正确

3. **进程管理**
   ```bash
   /bin/busybox ps
   /bin/busybox sleep 5
   ```
   **预期**: 进程信息正确，sleep 正常工作

4. **I/O 操作**
   ```bash
   /bin/busybox echo "test" > /tmp/test.txt
   /bin/busybox cat /tmp/test.txt
   ```
   **预期**: 文件读写正常

**问题记录**:
- 记录所有失败命令
- 记录错误信息
- 分析根本原因
- 修复问题

---

### 📋 测试阶段 2: 动态链接 busybox (3-5 天)

**目标**: 验证动态链接功能

**测试用例**:

1. **库加载**
   ```bash
   ldd /bin/busybox
   ```
   **预期**: 显示所有依赖库

2. **基本命令**
   ```bash
   /bin/busybox ls /
   /bin/busybox echo "test"
   ```
   **预期**: 命令正常执行

3. **符号解析**
   ```bash
   # 使用各种命令测试符号解析
   /bin/busybox grep "test" /etc/passwd
   /bin/busybox awk '{print $1}' /etc/passwd
   ```
   **预期**: 符号正确解析

4. **重定位**
   ```bash
   # 运行复杂命令测试重定位
   /bin/busybox find / -name "*.txt"
   ```
   **预期**: 程序正常运行，无重定位错误

**问题记录**:
- 记录库加载失败
- 记录符号解析失败
- 记录重定位错误
- 分析并修复问题

---

### 📋 测试阶段 3: 复杂程序测试 (1-2 周)

**目标**: 验证复杂程序支持

**测试程序**:

1. **bash**
   ```bash
   /bin/bash
   # 测试交互式 shell
   echo "test"
   ls -la
   cd /tmp
   pwd
   ```
   **预期**: shell 正常工作

2. **coreutils**
   ```bash
   # 测试各种 coreutils 命令
   ls, cp, mv, rm, mkdir, chmod, chown
   ```
   **预期**: 所有命令正常工作

3. **多线程程序**
   ```bash
   # 如果有多线程程序
   ./multithread_test
   ```
   **预期**: 线程正确创建和同步

**问题记录**:
- 记录程序崩溃
- 记录功能异常
- 分析并修复问题

---

## 五、已知限制和待改进项

### 已知的限制

1. **仅支持 x86-64**
   - 不支持 32 位 ELF
   - 不支持其他架构

2. **符号版本控制简化**
   - 当前接受所有版本
   - 可能影响某些特定版本的程序

3. **无 IFUNC 支持**
   - 使用通用实现而非优化版本
   - 性能可能略低

4. **无延迟绑定**
   - 启动时解析所有符号
   - 启动时间可能略长

### 待改进项

1. **完整的符号版本匹配**
   - 实现版本字符串比较
   - 支持版本继承
   - 预计工作量: 1 周

2. **IFUNC 支持**
   - 检测 STT_GNU_IFUNC 符号
   - 调用解析器函数
   - 预计工作量: 1 周

3. **延迟绑定**
   - 实现 PLT 延迟绑定
   - 实现运行时符号解析
   - 预计工作量: 2-3 周

4. **性能优化**
   - 符号缓存
   - 哈希表优化
   - 预计工作量: 2-3 周

---

## 六、故障排除指南

### 问题 1: 库加载失败

**症状**: "library not found" 或 "cannot open shared object file"

**可能原因**:
- 库文件未部署到正确位置
- 库文件权限不正确
- 库搜索路径未设置

**解决方法**:
```bash
# 检查库文件位置
ls -la /lib64/

# 检查权限
chmod 755 /lib64/*.so*

# 验证库文件格式
file /lib64/libc.so.6
```

---

### 问题 2: 符号解析失败

**症状**: "undefined symbol" 或 "symbol not found"

**可能原因**:
- 依赖库未加载
- 符号版本不匹配
- 库文件损坏

**解决方法**:
```bash
# 检查所有依赖库
ldd /bin/busybox

# 重新部署库文件
cp libc.so.6 /lib64/

# 检查调试日志
# 查看 TMABI LINUX 日志输出
```

---

### 问题 3: 重定位失败

**症状**: "relocation error" 或程序崩溃

**可能原因**:
- 重定位类型不支持
- 库地址冲突
- 内存保护问题

**解决方法**:
```bash
# 检查调试日志
# 查看具体的重定位类型

# 检查内存映射
# 验证库地址是否正确

# 尝试重新部署库文件
```

---

### 问题 4: 程序崩溃

**症状**: 程序启动后立即崩溃

**可能原因**:
- 构造函数调用失败
- TLS 初始化失败
- 内存访问错误

**解决方法**:
```bash
# 检查调试日志
# 查看崩溃时的日志输出

# 验证库文件完整性
file /lib64/*.so*

# 尝试使用静态链接版本测试
```

---

## 七、成功标准

### Phase 2 完成标准

- [x] **内核实现完成** - 所有必要的内核功能已实现 ✅
- [x] **构建系统更新** - 所有新文件已添加到构建系统 ✅
- [x] **文档完整** - 所有设计和实现已文档化 ✅
- [ ] **静态 busybox 运行** - 能够运行静态链接的 busybox ⏳
- [ ] **动态 busybox 运行** - 能够运行动态链接的 busybox ⏳
- [ ] **基本命令工作** - ls, cat, echo, pwd 等命令正常工作 ⏳

### 预期时间线

- **部署准备**: 1 天
- **静态 busybox 测试**: 3-5 天
- **动态 busybox 测试**: 3-5 天
- **问题修复**: 1-2 周
- **复杂程序测试**: 2-3 周

**总计**: 4-6 周完成整个 Phase 2

---

## 八、下一步行动

### 立即行动 (今天)

1. **获取 glibc 库文件**
   - 从 Linux 系统复制或下载
   - 验证文件完整性

2. **部署到 TMFS**
   - 创建 /lib64 目录
   - 复制库文件
   - 设置权限

3. **获取 busybox**
   - 下载静态链接版本
   - 部署到 /bin

### 短期行动 (本周)

1. **测试静态链接的 busybox**
   - 启动 TimeOS
   - 运行基本命令
   - 记录问题

2. **获取动态链接的 busybox**
   - 下载或构建
   - 部署到 /bin

### 中期行动 (1-2 周)

1. **测试动态链接的 busybox**
   - 验证库加载
   - 验证符号解析
   - 修复问题

2. **测试复杂程序**
   - bash
   - coreutils
   - 其他程序

### 长期行动 (1 个月)

1. **完善功能**
   - 符号版本控制
   - 性能优化
   - 稳定性改进

2. **文档更新**
   - 更新用户文档
   - 更新开发文档
   - 创建教程

---

## 九、参考资源

### 技术文档

- [ELF Specification](https://refspecs.linuxfoundation.org/elf/elf.pdf)
- [System V ABI AMD64](https://refspecs.linuxfoundation.org/elf/x86_64-abi-0.99.pdf)
- [glibc Source Code](https://sourceware.org/git/?p=glibc.git)
- [Linux Dynamic Linking](https://www.akkadia.org/drepper/dsohowto.pdf)

### 内部文档

- `docs/GLIBC_DYNAMIC_LINKING_PLAN.md` - 实现计划
- `docs/PHASE2_GLIBC_COMPLETION.md` - 完成报告
- `docs/PHASE2_FINAL_STATUS.md` - 最终状态
- `docs/PHASE2_COMPLETE_REPORT.md` - 完成总结
- `docs/PHASE2_FINAL_IMPLEMENTATION_SUMMARY.md` - 实现总结

### 工具和资源

- [Busybox](https://busybox.net/)
- [glibc](https://www.gnu.org/software/libc/)
- [musl libc](https://musl.libc.org/)

---

## 十、联系和支持

### 问题报告

如发现问题，请记录：
1. 问题描述
2. 重现步骤
3. 预期行为
4. 实际行为
5. 调试日志
6. 环境信息

### 开发进展

- 内核实现: 100% ✅
- 部署准备: 0% ⏳
- 测试完成: 0% ⏳

---

**最后更新**: 2026-02-26  
**维护者**: TimeOS Team  
**状态**: 内核完成，待部署测试

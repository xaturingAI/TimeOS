# glibc 动态链接支持实现计划

**状态**: 进行中  
**目标**: 让 TimeOS 能够运行动态链接的 glibc 程序（如 busybox）

## 已完成的工作

### 1. 基础设施 ✅
- [x] 创建动态链接器头文件 `tmabi_linux_dynlink.h`
- [x] 创建动态链接器实现文件 `tmabi_linux_dynlink.c`
- [x] 更新 `TM_LINUX_PROCESS_DATA` 结构，添加动态链接相关字段
- [x] 在进程创建时初始化动态链接器上下文
- [x] 更新 ELF 加载器以检测 `PT_INTERP` 段
- [x] 更新辅助向量以支持 `AT_BASE` 指向动态链接器

### 2. 标准文件描述符 ✅
- [x] stdin (fd 0) 连接到 `/Devices/Hardware/tty`
- [x] stdout (fd 1) 连接到 `/Devices/Hardware/tty`
- [x] stderr (fd 2) 连接到 `/Devices/Hardware/tty`

### 3. 环境变量 ✅
- [x] `HOME=/home/root`
- [x] `PATH=/bin:/usr/bin:/sbin:/usr/sbin`
- [x] `USER=root`
- [x] `LOGNAME=root`
- [x] `SHELL=/bin/sh`
- [x] `TERM=linux`
- [x] `PWD=/`
- [x] `LANG=C`
- [x] `SHLVL=1`

### 4. 辅助向量 ✅
- [x] `AT_PHDR` - 程序头地址
- [x] `AT_PHENT` - 程序头条目大小
- [x] `AT_PHNUM` - 程序头数量
- [x] `AT_PAGESZ` - 页面大小
- [x] `AT_ENTRY` - 程序入口点
- [x] `AT_BASE` - 动态链接器基地址（如果存在）
- [x] `AT_UID`, `AT_EUID`, `AT_GID`, `AT_EGID` - 用户/组 ID
- [x] `AT_PLATFORM` - 平台字符串（待完善）
- [x] `AT_HWCAP` - 硬件能力（待完善）
- [x] `AT_CLKTCK` - 时钟频率
- [x] `AT_RANDOM` - 随机数据（待完善）

## 需要完成的工作

### 优先级 1: 核心动态链接功能 🔴

#### 1.1 共享库加载 (`TmDynLinkLoadLibrary`)
**当前状态**: 存根实现  
**需要实现**:
- 解析 ELF 共享库头部
- 加载 `PT_LOAD` 段到进程地址空间
- 处理 `PT_DYNAMIC` 段
- 解析 `.dynsym` 和 `.dynstr` 节
- 处理 `DT_NEEDED` 依赖项
- 递归加载依赖库

**实现步骤**:
1. 读取并验证 ELF 头部
2. 遍历程序头，加载所有 `PT_LOAD` 段
3. 查找 `PT_DYNAMIC` 段
4. 解析动态节，提取：
   - `DT_STRTAB` - 字符串表
   - `DT_SYMTAB` - 符号表
   - `DT_HASH` - 哈希表
   - `DT_NEEDED` - 依赖库列表
   - `DT_PLTGOT` - GOT 地址
   - `DT_JMPREL` - PLT 重定位
   - `DT_RELA` / `DT_REL` - 重定位条目
5. 对每个 `DT_NEEDED` 递归调用 `TmDynLinkLoadLibrary`
6. 将库添加到已加载库列表

#### 1.2 符号解析 (`TmDynLinkResolveSymbol`)
**当前状态**: 存根实现  
**需要实现**:
- 在已加载库中查找符号
- 使用 ELF 哈希表加速查找
- 处理符号版本控制（glibc 需要）
- 处理弱符号和强符号

**实现步骤**:
1. 遍历所有已加载库
2. 对每个库，使用哈希表查找符号名
3. 检查符号是否已定义（`st_shndx != SHN_UNDEF`）
4. 返回第一个找到的定义
5. 处理符号可见性（`st_other`）

#### 1.3 重定位处理 (`TmDynLinkApplyRelocations`)
**当前状态**: 部分实现（支持 `R_X86_64_RELATIVE` 和 `R_X86_64_GLOB_DAT`）  
**需要完善**:
- `R_X86_64_JUMP_SLOT` - PLT 重定位
- `R_X86_64_64` - 64 位绝对重定位
- `R_X86_64_PC32` - 32 位 PC 相对重定位
- `R_X86_64_GOTPCREL` - GOT PC 相对重定位

**x86-64 重定位类型**:
```c
R_X86_64_NONE       0   // 无操作
R_X86_64_64         1   // S + A
R_X86_64_PC32       2   // S + A - P
R_X86_64_GOT32      3   // G + A
R_X86_64_PLT32      4   // L + A - P
R_X86_64_COPY       5   // 复制数据
R_X86_64_GLOB_DAT   6   // S
R_X86_64_JUMP_SLOT  7   // S
R_X86_64_RELATIVE   8   // B + A
R_X86_64_GOTPCREL   9   // G + GOT + A - P
```

#### 1.4 动态链接器加载 (`TmDynLinkLoadInterpreter`)
**当前状态**: 存根实现  
**需要实现**:
- 加载 `ld-linux-x86-64.so.2`
- 解析其入口点
- 准备将其作为程序入口点执行

**关键挑战**:
- 动态链接器本身也是共享库
- 需要在加载主程序之前加载
- 需要将控制权转移给动态链接器
- 动态链接器会完成剩余的重定位工作

### 优先级 2: glibc 特定支持 🟡

#### 2.1 符号版本控制
glibc 使用符号版本控制来维护 ABI 兼容性。需要支持：
- `@@` 和 `@` 版本标记
- 版本定义（`verdef`）
- 版本需求（`verneed`）

#### 2.2 TLS (Thread Local Storage)
glibc 程序可能使用 TLS。需要支持：
- `R_X86_64_TPOFF32` 重定位
- `R_X86_64_DTPMOD64` 重定位
- `R_X86_64_DTPOFF64` 重定位
- 设置 `FS` 寄存器指向 TLS 块

#### 2.3 IFUNC (Indirect Functions)
glibc 使用 IFUNC 进行运行时函数选择。需要支持：
- `STT_GNU_IFUNC` 符号类型
- 调用 IFUNC 解析函数
- 使用返回的函数指针

#### 2.4 构造函数和析构函数
共享库可以有初始化/清理函数：
- `DT_INIT` / `DT_FINI`
- `DT_INIT_ARRAY` / `DT_FINI_ARRAY`
- 需要在适当时候调用这些函数

### 优先级 3: 文件系统布局 🟢

#### 3.1 创建库目录结构
需要在 Layout E 中创建 Linux 库的存放位置：
```
/Software/glibc/2.35-linux-x64/
  Files/
    lib/
      ld-linux-x86-64.so.2
      libc.so.6
      libc_nonshared.a
      libpthread.so.0 -> libc.so.6
      libm.so.6 -> libc.so.6
      libdl.so.2 -> libc.so.6
      librt.so.1 -> libc.so.6
    usr/
      lib/
        libc.so (符号链接)
```

#### 3.2 创建符号链接
Linux 程序期望在标准位置找到库：
```
/lib64/ld-linux-x86-64.so.2 -> /Software/glibc/.../Files/lib/ld-linux-x86-64.so.2
/lib/x86_64-linux-gnu/libc.so.6 -> /Software/glibc/.../Files/lib/libc.so.6
```

### 优先级 4: 测试和调试 🔵

#### 4.1 测试计划
1. **静态链接 busybox** - 应该已经可以工作
2. **动态链接 busybox** - 需要完整的动态链接支持
3. **简单 C 程序** - 测试基本的库调用
4. **多线程程序** - 测试 libpthread
5. **复杂程序** - 测试符号版本控制和 IFUNC

#### 4.2 调试工具
需要添加调试日志和验证：
- 记录加载的库
- 记录解析的符号
- 记录处理的重定位
- 验证内存映射
- 验证重定位结果

## 实现路线图

### 阶段 1: 基础共享库加载 (1-2 周)
1. 实现 `TmDynLinkLoadLibrary` 的完整版本
2. 实现基本的符号解析
3. 实现 `R_X86_64_GLOB_DAT` 和 `R_X86_64_JUMP_SLOT` 重定位
4. 测试加载简单的共享库

### 阶段 2: 动态链接器集成 (1-2 周)
1. 实现 `TmDynLinkLoadInterpreter` 加载 ld-linux
2. 修改 ELF 加载器以正确处理 `PT_INTERP`
3. 设置正确的入口点（动态链接器而不是主程序）
4. 测试动态链接的简单程序

### 阶段 3: glibc 特定功能 (2-3 周)
1. 实现符号版本控制
2. 实现 TLS 支持
3. 实现构造函数/析构函数调用
4. 测试 glibc 程序

### 阶段 4: busybox 集成 (1-2 周)
1. 获取动态链接的 busybox 二进制文件
2. 在 Layout E 中设置 glibc 库
3. 测试 busybox 启动
4. 修复任何问题

## 关键挑战

### 1. 内存管理
- 需要正确映射共享库的段
- 需要处理不同的内存保护（RX, RW, R）
- 需要对齐到页面边界
- 需要处理 BSS 段（零初始化数据）

### 2. 符号解析复杂性
- glibc 有数千个符号
- 符号版本控制增加了复杂性
- 需要处理弱符号和强符号
- 需要处理符号可见性

### 3. 重定位性能
- 动态链接的程序可能有数万条重定位
- 需要高效的符号查找
- 需要正确处理 PLT/GOT

### 4. 兼容性
- glibc 期望特定的行为
- 需要模拟 Linux 内核的某些行为
- 需要处理不同的 glibc 版本

## 当前代码状态

### 已实现的功能
- ✅ 基本的 ELF 加载
- ✅ PT_INTERP 检测
- ✅ 辅助向量设置
- ✅ 动态链接器框架结构
- ✅ 标准文件描述符
- ✅ 环境变量

### 需要实现的功能
- 🔴 完整的共享库加载
- 🔴 完整的符号解析
- 🔴 完整的重定位处理
- 🔴 动态链接器加载和执行
- 🟡 符号版本控制
- 🟡 TLS 支持
- 🟡 构造函数调用
- 🟢 文件系统布局
- 🔵 测试框架

## 下一步行动

1. **立即**: 完成 `TmDynLinkLoadLibrary` 的实现
2. **本周**: 实现完整的符号解析和重定位
3. **下周**: 实现动态链接器加载
4. **两周内**: 测试简单的动态链接程序
5. **一个月内**: 让 busybox 工作

## 参考资源

- [ELF Specification](https://refspecs.linuxfoundation.org/elf/elf.pdf)
- [System V ABI AMD64](https://refspecs.linuxfoundation.org/elf/x86_64-abi-0.99.pdf)
- [glibc Source Code](https://sourceware.org/git/?p=glibc.git)
- [Linux Dynamic Linking](https://www.akkadia.org/drepper/dsohowto.pdf)
- [ELF Symbol Resolution](https://flapenguin.me/elf-dt-hash)

## 注意事项

1. **不要复制 Linux 内核代码** - 按照 AGENTS.md 的要求，不能复制 GPLv2 代码
2. **参考 BSD 实现** - 可以参考 FreeBSD 的 rtld-elf
3. **保持代码清晰** - 添加充分的注释和文档
4. **测试驱动开发** - 每实现一个功能都要测试
5. **性能考虑** - 动态链接是启动时的关键路径

---

**最后更新**: 2026-02-26  
**负责人**: AI Agent

# TOhosFileStream 使用手册

> OHOS（HarmonyOS NEXT）平台下对 `file://` 授权 URI 的全功能随机读写流。
> 单元：`framework/src/main/pascal/corelib/ohos/fpg_ohos_filestream.pas`
> 依赖：`fpg_ohos`（桥框架）、`Classes`、`SysUtils`（自动间接引入 `SyncObjs`）
> 桥协议：v7（命令 21 + ArrayBuffer 二进制通道）

---

## 目录

1. [为什么需要它](#1-为什么需要它)
2. [工作原理](#2-工作原理)
3. [API 参考](#3-api-参考)
4. [使用示例](#4-使用示例)
5. [注意事项与限制](#5-注意事项与限制)
6. [异常与错误码](#6-异常与错误码)
7. [性能特征](#7-性能特征)
8. [与 TFileStream 的对照](#8-与-tfilestream-的对照)

---

## 1. 为什么需要它

系统文件选择器（`TfpgOhosFilePicker`）或系统"另存为"返回的文件位置形如：

```
file://docs/storage/Users/currentUser/Download/ESC.INF
```

这是**带临时授权的 URI**，位于应用沙箱之外：

- POSIX `open()` / FPC `TFileStream` **无法直接打开**（路径不在沙箱内）；
- 原生 `oh_file_uri.h`（libohfileuri.so）头注释明确不支持此类 media library URI 转换；
- 必须经过系统文件管理服务代理 —— ArkTS 侧 `@kit.CoreFileKit` 的 `fs.*Sync` API 读写。

`TOhosFileStream` 把这条代理链路封装成标准 `TStream` 派生类，**用法与 `TFileStream` 基本一致**，
凡是接受 `TStream` 的代码（`TStringList.LoadFromStream`、`TMemoryStream.CopyFrom`、
`TBitmap.SaveToStream` 等）都可以直接使用。

---

## 2. 工作原理

### 2.1 三层同步桥

```
Pascal 主线程                    C++ (libfp_bridge.so)                ETS (JS 线程)
─────────────                   ─────────────────────               ─────────────────
TOhosFileStream.Read
  └─ IoSync                     导出函数 ohos_file_io(reqId, op, …)  fs.openSync
      ① 登记 TEvent 到挂起表  ──→ 打包命令 21 + ArrayBuffer  ──→      fs.readSync
      ② 调 ohos_file_io           (线程安全函数 tsfn 投送)            fs.writeSync …
      ③ WaitFor(30s) 阻塞 ────────────────────────────────────────┐
                                                                  │ fpbridge.
        ④ 回传：读 Json+Data ←── FileIoResultCallback ←── notifyFileIoResult
              （锁内摘除+SetEvent，运行于 JS 线程）               (reqId, json, data?)
      ⑤ 取结果返回
```

每个 I/O 子操作都是一次完整的请求/响应往返：Pascal 线程阻塞在 `TEvent` 上，
ETS 在 JS 线程同步执行 fs 调用后通过 NAPI 回传，回调拷贝数据、摘除请求、
`SetEvent` 唤醒 Pascal 线程。

### 2.2 子操作（op 编码）

| op | 名称 | 对应 fs 调用 | 说明 |
|---|---|---|---|
| 0 | OPEN | `fs.openSync(uri, mode)` | 返回 ETS 句柄 id + 文件大小 |
| 1 | READ | `fs.readSync(fd, buf, {offset,length})` | **pread 语义**：显式文件偏移 |
| 2 | WRITE | `fs.writeSync(fd, buf, {offset,length})` | **pwrite 语义** |
| 3 | TRUNCATE | `fs.truncateSync(fd, len)` | 截断/扩展（扩展区补 0） |
| 4 | FSYNC | `fs.fsyncSync(fd)` | 刷盘（`Flush`） |
| 5 | CLOSE | `fs.closeSync(file)` | 幂等，析构自动调用 |
| 6 | STAT | `fs.statSync(uri)` | 免打开探测（FileExists/FileSize） |
| 7 | DELETE | `fs.unlinkSync(uri)` | 删除 |

### 2.3 关键语义

- **pread/pwrite 偏移语义**：READ/WRITE 都携带显式文件偏移，ETS 侧不移动
  共享 fd 的文件指针。`Seek` 只改 Pascal 侧逻辑位置 `FPosition`，不发任何 IPC，
  因此 Seek 是**零开销**的。
- **分块透传**：单次往返最多 1MB（`IO_CHUNK`）。`Read/Write(Count > 1MB)`
  自动拆成多次往返拼接，调用方无感，可读写任意大文件。
- **句柄**：OPEN 返回的 ETS 句柄是 ETS 侧 `Map<number, fs.File>` 的自增 id，
  后续操作透传；`Destroy` 自动 CLOSE。
- **同步超时**：每次往返最多等待 30 秒，超时抛 `EStreamError`（视为链路故障）。

### 2.4 生命周期

```
Create(uri, mode)  ──OPEN──→  FHandle := ETS句柄; FSize := 远端大小
  │
  ├─ Read/Write/Seek/Size/Flush   （N 次往返；Seek 不往返）
  │
Destroy / Free       ──CLOSE─→  ETS 关闭 fs.File（异常被吞掉，不掩盖原异常）
```

---

## 3. API 参考

### 3.1 TOhosFileStream

```pascal
TOhosFileStream = class(TStream)
public
  constructor Create(const AUri: string; Mode: Word);
  destructor  Destroy; override;

  function  Read(var Buffer; Count: Longint): Longint; override;
  function  Write(const Buffer; Count: Longint): Longint; override;
  function  Seek(const Offset: Int64; Origin: TSeekOrigin): Int64; override;

  procedure Flush;               // fsync 刷盘，失败抛 EStreamError
  function  FileName: string;    // 返回构造时的 URI（兼容 TFileStream 习惯）

  property  Uri: string read FUri;
  property  Handle: Integer read FHandle;   // ETS 句柄 id，-1=未打开
end;
```

**Mode 参数**（与 `TFileStream` 完全兼容，忽略共享位 `fmShareXxx`）：

| Mode | 行为 | 对应 fs.OpenMode |
|---|---|---|
| `fmOpenRead` | 只读打开，文件必须存在 | READ_ONLY (0) |
| `fmOpenWrite` | 只写打开，**不截断**，文件必须存在 | WRITE_ONLY (2) |
| `fmOpenReadWrite` | 读写打开，不截断，文件必须存在 | READ_WRITE (4) |
| `fmCreate` | 不存在则创建、存在则**清空**，可读写 | CREATE \| TRUNC \| READ_WRITE (580) |

打开失败抛 `EFOpenError`；`fmCreate` 失败抛 `EFCreateError`（与 `TFileStream` 对齐）。

**继承自 TStream 的常用成员全部可用**：

- `Position: Int64`（可读写，写 = `Seek(soBeginning)`）
- `Size: Int64`（读 = 缓存的文件大小；写 = `SetSize64` 截断/扩展）
- `ReadBuffer / WriteBuffer`（数量不符时抛异常）
- `CopyFrom(Source, Count)`（`Count=0` 时从源当前位置复制到 EOF）
- `ReadByte / WriteByte / ReadAnsiString / …` 等 TStream 便利方法

### 3.2 免打开工具函数

```pascal
function  OhosFileExists(const AUri: string): Boolean;   // 不存在/无权限返回 False
function  OhosFileSize(const AUri: string): Int64;       // 失败抛 EStreamError
procedure OhosDeleteFile(const AUri: string);            // 失败抛 EStreamError
```

---

## 4. 使用示例

### 4.1 最小骨架（配合文件选择器读取文本）

```pascal
uses
  Classes, SysUtils, fpg_ohos_filestream;

var
  Uris: TStringArray;      // fpg_ohos_filepicker.TPickerStringArray
  St: TStream;
  Lines: TStringList;
begin
  Uris := TfpgOhosFilePicker.OpenDocument('txt,log', False);
  if Length(Uris) = 0 then Exit;             // 用户取消

  St := TOhosFileStream.Create(Uris[0], fmOpenRead);
  try
    Lines := TStringList.Create;
    try
      Lines.LoadFromStream(St);              // TStream 标准用法
      ShowMessage(Lines.Text);
    finally
      Lines.Free;
    end;
  finally
    St.Free;
  end;
end;
```

### 4.2 保存：写新文件 / 覆盖写

```pascal
var
  St: TStream;
  Data: TBytes;
begin
  // fmCreate：不存在则创建；存在则清空重写
  St := TOhosFileStream.Create(SaveUri, fmCreate);
  try
    Data := TEncoding.UTF8.GetBytes(Memo.Text);
    St.WriteBuffer(Data[0], Length(Data));   // WriteBuffer 保证写满，否则抛异常
    St.Flush;                                // fsync，确保落盘后再关
  finally
    St.Free;                                 // 自动 CLOSE
  end;
end;
```

### 4.3 读二进制到内存

```pascal
var
  St: TOhosFileStream;
  Buf: TBytes;
begin
  St := TOhosFileStream.Create(Uri, fmOpenRead);
  try
    SetLength(Buf, St.Size);
    if St.Size > 0 then
      St.ReadBuffer(Buf[0], St.Size);        // 自动 1MB 分块，大文件也安全
  finally
    St.Free;
  end;
end;
```

### 4.4 流式复制（URI → URI，恒定内存）

```pascal
procedure OhosCopyFile(const ASrcUri, ADstUri: string);
var
  Src, Dst: TStream;
begin
  Src := TOhosFileStream.Create(ASrcUri, fmOpenRead);
  try
    Dst := TOhosFileStream.Create(ADstUri, fmCreate);
    try
      Dst.CopyFrom(Src, 0);                  // Count=0：源定位到起点复制到 EOF
      Dst.Flush;
    finally
      Dst.Free;
    end;
  finally
    Src.Free;
  end;
end;
```

> 注意：`CopyFrom` 内部用 `TStream` 默认缓冲区逐块搬运，每块都是一次
> 同步 IPC 往返。复制 URI 文件到沙箱内时，目标侧用普通 `TFileStream` 更快：
> `Dst := TFileStream.Create(SandboxPath, fmCreate)`。

### 4.5 随机读写（修改文件中间内容）

```pascal
var
  St: TOhosFileStream;
  B: Byte;
begin
  St := TOhosFileStream.Create(Uri, fmOpenReadWrite);   // 不截断
  try
    // 读第 1024 字节
    St.Position := 1024;
    B := St.ReadByte;

    // 改写文件头 4 字节
    St.Position := 0;
    St.WriteBuffer(PtrUInt($04034B50), 4);

    // 从末尾定位（soEnd）
    St.Seek(-16, soEnd);
    // …读尾部结构…
  finally
    St.Free;
  end;
end;
```

### 4.6 追加到文件末尾

```pascal
var
  St: TOhosFileStream;
begin
  St := TOhosFileStream.Create(Uri, fmOpenReadWrite);
  try
    St.Seek(0, soEnd);                       // 逻辑位置移到 EOF
    St.WriteBuffer(AppendData[0], Length(AppendData));
    St.Flush;
  finally
    St.Free;
  end;
end;
```

### 4.7 稀疏写（越过 EOF）

```pascal
St := TOhosFileStream.Create(Uri, fmOpenReadWrite);
try
  St.Position := St.Size + 100;              // 越过 EOF 100 字节
  St.WriteBuffer(Data[0], Length(Data));     // 中间 100 字节空洞自动补 0
finally
  St.Free;
end;
```

### 4.8 截断与预分配

```pascal
St := TOhosFileStream.Create(Uri, fmOpenReadWrite);
try
  St.Size := 0;                              // 清空（truncate 到 0）
  // …重写…
  St.Size := 64 * 1024 * 1024;               // 扩展到 64MB，新增区域为 0
finally
  St.Free;
end;
```

### 4.9 免打开探测与删除

```pascal
if OhosFileExists(Uri) then
begin
  if OhosFileSize(Uri) > 100 * 1024 * 1024 then
    raise Exception.Create('文件超过 100MB 限制');
  OhosDeleteFile(Uri);
end;
```

### 4.10 配合 TMemoryStream / 加密等中间层

```pascal
var
  Remote, Mem: TStream;
begin
  // URI → 内存（解密/处理）→ 回写
  Remote := TOhosFileStream.Create(Uri, fmOpenRead);
  try
    Mem := TMemoryStream.Create;
    try
      Mem.CopyFrom(Remote, 0);
      DecryptInPlace(Mem);
      // 处理完成后回写
      Remote.Free;
      Remote := TOhosFileStream.Create(Uri, fmCreate);   // 清空重开
      Remote.CopyFrom(Mem, 0);
    finally
      Mem.Free;
    end;
  finally
    Remote.Free;
  end;
end;
```

### 4.11 健壮的异常处理模板

```pascal
uses
  Classes, SysUtils, fpg_ohos_filestream;

procedure SafeRead(const AUri: string);
var
  St: TStream;
begin
  try
    St := TOhosFileStream.Create(AUri, fmOpenRead);
  except
    on E: EFOpenError do
    begin
      // 文件不存在 / URI 授权失效 / 桥不可用
      ShowMessage('无法打开：' + E.Message);
      Exit;
    end;
  end;
  try
    // …正常读写…
  except
    on E: EWriteError do  ShowMessage('只读流，拒绝写入');
    on E: EStreamError do ShowMessage('I/O 错误：' + E.Message);  // 含 OHOS errCode
  end;
  St.Free;
end;
```

---

## 5. 注意事项与限制

### 5.1 调用线程

- **必须在 Pascal 主线程（UI 线程）调用**。`IoSync` 会阻塞等待 ETS 回传；
  回传由 JS 线程投递，若在 JS 线程自身调用会死锁（桥消息泵被阻塞）。
- **同一个流对象不是线程安全的**：`FPosition/FSize` 无锁。多线程各自打开
  自己的 `TOhosFileStream` 实例是安全的（挂起请求表有全局锁保护）。

### 5.2 URI 授权

- 选择器返回的 `file://docs/...` URI 是**临时授权，应用退出即失效**。
  需要持久访问必须由应用层另行 `fileIo.persistPermission`（本单元不涉及）。
- **写权限依赖 ROM/FileManager 实现**：某些系统对 picker URI 只授予读权限，
  `fmOpenReadWrite/fmCreate` 可能在真机上失败（OHOS errCode 13900001 EPERM）。
  建议写操作失败时向用户提示并回退到"另存到沙箱"。
- 文档 URI（Download 目录）通常可写；媒体库 URI（`file://media/...`）一般只读。

### 5.3 阻塞与超时

- 每次 Read/Write/Flush/SetSize 都是**同步阻塞 IPC**（tsfn + JS 线程 + NAPI 回传），
  默认超时 30 秒。不要在触摸事件等需要快速返回的回调里做大块 I/O；
  大文件操作建议配合进度提示，或先复制到沙箱再处理。
- 超时/桥缺失（旧版 .so 无 `ohos_file_io` 符号）抛 `EStreamError`。

### 5.4 语义差异

- `fmOpenWrite` **不截断**（与 `TFileStream` 一致）；要清空请用 `fmCreate` 或 `Size := 0`。
- `Seek` 越过 EOF 后**读**返回 0 字节；**写**产生稀疏文件（空洞补 0）。
- `Seek` 到负位置会被钳制到 0。
- `Handle` 是 ETS 侧逻辑句柄，**不是 POSIX fd**，不能传给 `THandleStream` 或 `fpRead`。
- 共享位（`fmShareDenyWrite` 等）被忽略 —— 系统文件管理服务没有对应语义。
- `Flush` 只保证 fsync；句柄关闭（`Free`）本身也会由 ETS 关闭文件，
  但重要数据建议显式 `Flush`。

### 5.5 析构安全

- `Destroy` 自动 CLOSE 且**吞掉关闭异常**（避免析构中抛异常掩盖原异常）。
  若关闭时可能有未刷盘数据，请在 `Free` 前显式 `Flush` 并捕获其异常。

### 5.6 已知待验证项（DevEco 真机）

1. `fs.openSync` 十进制模式位传参的实际行为；
2. `readSync/writeSync` options.offset 的 pread/pwrite 语义；
3. picker URI 授权有效期与跨句柄复用；
4. v7 版本握手，及旧版桥 .so 缺符号时的报错路径。

---

## 6. 异常与错误码

| 异常 | 触发场景 |
|---|---|
| `EFOpenError` | fmOpenRead/Write/ReadWrite 打开失败（文件不存在、无权限、桥错误） |
| `EFCreateError` | fmCreate 失败 |
| `EWriteError` | 只读流执行 Write/SetSize；或写返回 0 字节 |
| `EStreamError` | 桥符号缺失、I/O 超时、任意子操作 code≠0（消息中含 OHOS errCode） |
| `EReadError` | 由 `ReadBuffer` 在短读时抛出（TStream 基类行为） |

异常消息格式示例：

```
TOhosFileStream: I/O 错误 op=0 uri=file://docs/... OHOS=13900002
```

常见 OHOS errCode：`13900001` EPERM（无权限）、`13900002` ENOENT（不存在）、
`13900008` EBADF（句柄无效，如重复关闭）、`13900015/13900042` 用户取消类。

---

## 7. 性能特征

| 操作 | IPC 往返次数 | 备注 |
|---|---|---|
| Create / Free | 1（OPEN/CLOSE） | OPEN 同时取回文件大小 |
| Seek / Position | **0** | 纯本地逻辑位置 |
| Size（读） | 0 | 缓存值，由最近一次操作回传刷新 |
| Read/Write | ⌈Count / 1MB⌉ | 分块透传 |
| Flush / SetSize | 1 | fsync / truncate |
| OhosFileExists/Size/Delete | 1 | 免打开 |

单次往返 ≈ tsfn 投送 + JS 线程同步 fs 调用 + NAPI 回传，正常为毫秒级。
**不适合高频小量 I/O 场景**（如逐字节解析）——应一次读入内存或大块缓冲处理。

---

## 8. 与 TFileStream 的对照

| 能力 | TFileStream | TOhosFileStream |
|---|---|---|
| 打开模式 | fmOpenRead/Write/ReadWrite/Create | 相同（共享位忽略） |
| Read/Write/Seek/Size | 内核文件表 | ETS fs 代理，pread/pwrite 偏移 |
| 截断/扩展 | Size := N | 相同（truncateSync） |
| Flush | FlushBuffers | fsyncSync |
| Handle | OS 句柄（可给 THandleStream） | ETS 逻辑句柄（仅诊断用） |
| FileName | 本地路径 | 返回 URI |
| 打开失败 | EFOpenError/EFCreateError | 相同 |
| 阻塞 | 否（系统调用） | **是**（同步 IPC，30s 超时） |
| 线程 | 可在任意线程用 | 必须在 Pascal 主线程调用 |
| 分块 | 无概念 | 1MB 自动分块（对调用方透明） |

---

*实现细节与桥协议见同目录《OHOS_FilePicker桥接实施记录.md》第二部分。*

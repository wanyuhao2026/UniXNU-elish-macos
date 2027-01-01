# 小米平板 5 Pro Wi-Fi (`elish`) 原生 macOS 27.3 移植工作区

本目录接手自 ChatGPT 分享会话《小米平板刷mac系统》（止于 `v0.8`），并改建在**真实最新开源上游**之上：

- [`elish-XNU/UniXNU-elish`](https://github.com/elish-XNU/UniXNU-elish)（2026-12-19 更新）：已在真机 `elish` 上跑通 iPadOS 17.7.11 主屏幕（`fastboot boot`、UFS/APFS、RAM Data、NT36523 触摸、PM8150 按键、KTZ8866 背光、QCA6390 Wi-Fi/BT 内核栈）
- [`elish-XNU/elish-uefi`](https://github.com/elish-XNU/elish-uefi)：`elish` 的 Mu-Silicium UEFI 覆盖层（基底为 `xVanTuring/uefi-pipa` @ `1f6a1520f84c699a6f748e7b0b0ee72b79c7997b`）
- [`DevEslam1/UniXNU-pipa-macos27`](https://github.com/DevEslam1/UniXNU-pipa-macos27)：同款骁龙 870（SM8250-AC）的 macOS 27.3 (`26C5035r`) 格式 2 工程，包含三层软件 PAC（`HAS_SW_PAC`）和 11 个 `xnu-12377` 补丁
- [`UniXNU/UniXNU`](https://github.com/UniXNU/UniXNU)：主构建框架及 `macos-27.3-26C5035r` OS profile

## 目标设备参数（已用连接实机 `7695b2d4` 的 `/proc/iomem` 与 GPT 核实）

- 机型：小米平板 5 Pro Wi-Fi（`elish`，6GB + 128GB，BL 已解锁）
- SoC：Qualcomm Snapdragon 870（SM8250-AC / Kryo 585，ARMv8.2-A，无硬件 PAC）
- DRAM：`base = 0x80000000`，6 GiB `dram_size = 0x180000000`（`/proc/iomem` 实测：两个 bank `0x80000000+0x3cc00000`、`0xc0000000+0x140000000`，跨度 `0x80000000..0x200000000`，`MemTotal 5744652 kB`）
- `userdata`（LUN 0）：`first_lba = 0x290000`，`last_lba = 0x1d387fa`（30640122），`lba_bytes = 4096`
- `boot_a` / `boot_b`：各 192 MiB（49152 × 4 KiB）；`[payload] size_mib = 180` 使 `boot.img` 不超过分区
- 时钟：硬件 `CNTFRQ_EL0 = 19200000 Hz`；macOS 27 通过 `timebase-hz=24000000 timebase-user=1` 按 `5/4` 缩放
- 启动策略：优先 `fastboot boot` 临时启动 + GOP 软件渲染，不改写安卓分区

## 与 `pipa`（小米平板 6）的关键硬件差异（不可直接照抄）

| 子系统 | `pipa`（小米平板 6） | `elish`（小米平板 5 Pro Wi-Fi） |
| --- | --- | --- |
| 内存 | 16 GiB 升级机（`0x980000000`） | 6 GiB（`0x180000000`），`owned_memory_size` 设为 4 GiB |
| 分区 LBA | `0x293000..0x1d387fa` | `0x290000..0x1d387fa` |
| 屏幕 | 1800×2880 双 DSI（144Hz） | 1600×2560 k81 双 CPhY（120Hz） |
| 触摸 | Novatek NT36532 | Novatek NT36523（SPI QUPv3 SE4, IRQ TLMM 39, 无 reset GPIO） |
| UEFI | `uefi-pipa` | `uefi-pipa @ 1f6a1520` + `elish-XNU/elish-uefi` 覆盖层 |

## 2026-12-31 `pipa` 12-30 拼裝狀態（分支 `merge/pipa-2026-12-31`）

> **已在本機打包 kernel-only `boot.img`（`out/bootimg-m1/boot-macos27-m1.img`，170,348,544 bytes，sha256 `95dbd02b…`；內含自編譯的 `SILICIUM_UEFI.fd` `194fba3e…`、清空 `/chosen` 的 `elish.dtb` `2ccaf30b…` 與 PAC 改寫後的 kernel-only `kernel.macho`，無 GPU／觸控／藍牙韌體、無 Data ramdisk）；2027-01-01 首次以 `fastboot boot` RAM-only 在 `elish` 真機開機：自編譯 UEFI 顯示 UniXNU 選單，短按電源鍵後 macOS 27.3 核心在面板上輸出 verbose 文字主控台，跑到 `IOFindBSDRoot` 等待 OS 卷（UUID `84581E99-85BE-4957-AC53-2947E887B3E4`），逾時後寫 NVRAM 失敗（`No _nvramController`）而停在該畫面；沒有 panic，尚無 macOS 根卷與 WindowServer。其後 commit `6c0edce` 修正 `NativeUfs` 註冊（裝置補丁 `18-no-native-ufs-personality.patch` 移除早期 `gIOKernelConfigTables` personality，source-storage glue 在 `IOStorageFamily` 載入後直接建立並啟動 `NativeUfs`），M1 參數補上 `native-ufs-root=1`、`native-ufs-root-noverify=1`（共 18 項）；CI run [53082616092](https://github.com/wanyuhao2026/UniXNU-elish-macos/actions/runs/53082616092) 已重建內核，本機已用新內核重打包上述 `boot.img`（`e341135a…`），並於 2027-01-01 11:58 再次以 `fastboot boot` RAM-only 上機：主控台顯示 `NativeUfs: no valid root manifest in userdata (status 1, magic 0831a27a 48d138ba)` 與 `PipaSourceStorage: NativeUfs platform=1 class=1 init=1 probe=1 attach=1 start=0`（UFS host bring-up 與 GPT 搜尋已在真機執行，因 userdata 仍是 Android 而 soft-fail）、`PipaSourceStorage: NativeRamBlock class=1 init=1 attach=1 start=0`，`Couldn't alloc class "NativeUfs"` 不再出現，最後仍停在 `IOFindBSDRoot` 與 `No _nvramController`。其後 commit `97b7ba2` 補上 RAM 後備的 NVRAM 控制器 `ElishNvramController`（`IONVRAMController` 子類，單一 8192-byte bank 對應 ADT 的 `nvram-bank-size=8192`／`nvram-bank-count=1`，由 `scripts/build-elish-ufs.py` 產生並編入 `libElishUfs.a`，glue 在 `postModLoad` 後 attach/register 到平台專家裝置並呼叫一次 `IODTNVRAM::sync()`）；CI run [53087546919](https://github.com/wanyuhao2026/UniXNU-elish-macos/actions/runs/53087546919) 已重建內核，本機已重打包 `boot-macos27-m1.img`（sha256 `95dbd02b…`），並於 2027-01-01 12:59 第三度以 `fastboot boot` RAM-only 上機：主控台顯示 `IONVRAMCHRPHandler.cpp:findCurrentBank:884 - currentBank=0, gen=0`、`[Subsystem: nvram] [Event: sync] completed with ret=00000000` 與 `PipaSourceStorage: ElishNvramController platform=1 class=1 init=1 attach=1 start=1 registered=1 nvram=1 sync=0`，`No _nvramController` 不再出現；`IOFindBSDRoot` 逾時後核心進入 XNU 內建的恢復流程，停在預期的 panic 畫面 `Reboot into Recovery (this panic is expected) @IOKitBSDInit.cpp:734`（frames 對應 `_IOFindBSDRoot.cold.1`、`_IOFindBSDRoot`、`_bsd_init`、`_kernel_bootstrap_thread`、`_Call_continuation`），其後 2027-01-01 傍晚已準備 macOS 根卷（`SHNGROOT` `userdata-root.img`，經確認以 sparse 映像寫入 userdata，清除 Android／HyperOS 資料）、3-module trust cache、60 GiB Data seed（`data.dbr`）與 owner `apfs_boot_util` shim，並以 21 項 M1 參數重打包 `boot-macos27-root1..4.img` 完成第 4–7 次 RAM-only 上機：第 4 次根卷掛載後缺 Data seed 而 panic（`offline scratch Data mount failed: 2`）；第 5 次 Data 以 60 GiB `isBig` 掛載但寫入回 errno 16（`kIOReturnNotReady`）；第 6 次 `sheng-data-persist=2 data-reset=1` 使持久 store 生效、launchd 啟動（`Darwin Bootstrapper Version 7.0.0`），但 Apple `apfs_boot_util` 的 `mount_by_role` 失敗使 `mount-phase-1` SIGABRT；第 7 次加 owner shim 後主控台出現多個使用者行程（如 `com.apple.Foundation.plutil`）與 `disk1 xid 145` APFS 交易統計、無 panic，但畫面被 DYLD shared region unnest 訊息佔滿，GUI 尚未確認（開機後主機 20:33–20:52 未見平板 USB／fastboot）。其後 2027-01-01 21:02–21:29 以本機 44 項參數（41 項 board 參數加 no-lc=1、pipa-panic-restart-after=0、pipa-wd=0）與 sheng-data-persist=2（無 data-reset=1）完成第 8–9 次 RAM-only 上機：root5（08bb506f…）未拍到即回 fastboot；root6（5ee9b96b…）停在主控台，照片顯示 AMFI Launch Constraint Violation 阻擋 WindowServer；root7（35533891…，no-lc=1）WindowServer 已 exec（pid 147）且 loginwindow／xpcproxy／sysmond／mdsync 執行，但 WindowServer 仍以 SIGABRT 結束（主控台僅見 [ws-insns]，crash 行只寫入 ramoops），GUI 尚未出現；Adreno 650／NativeMetal GPU addon 仍未建置；2027-01-01 22:07 第 10 次 RAM-only 上機（`root8`，`a6702133…`，commit `a629bbe` 以 `line_console()` 把 `boot_progress_exit()` 的 `crash:`／`crash reason:` 行鏡射到主控台，CI run 53147782460）的照片 11 讀到主控台上的 `[xnu] crash: p148 WindowServer sig6 PC18fbd5658 LR18fc11960 E0 F0 +f684000 bt 18fca54ac 191f63f34 194c335a0 194c1c624 191ebc2fc 194c335a8 194c1c624 191ebb10c 192113cac 191df9d78 180ee97c8 18fb3cf90`（跨兩行），以 26C5035r 分割 dyld shared cache（slide `+0xf684000`）符號化為 `___pthread_kill` ← `_pthread_kill` ← `_abort` ← `___WSSystemCanCompositeWithMetal_block_invoke` ← `activate_compositor_default_block_invoke` ← `_WSCompositorActivateDefault` ← `_WSInitialize` ← `_SLXServer` ← WindowServer `main+0x40` ← `dyld start`，即 WindowServer 在 `WSSystemCanCompositeWithMetal` 因沒有 Metal 裝置而 abort，GUI 仍未出現。** 完整來源、已併／延後清單、驗證結果與下一步見 [`docs/MERGE-2026-12-31.md`](docs/MERGE-2026-12-31.md)。

- XNU patch series 已併入 pipa 12-30 的 `03`/`07` 更新、新增 `15`/`16`/`17`，保留 elish 專屬 `12`/`13`/`14`（commit `30e9f63`），`check_xnu.py` → **190 / 190 patches applied**；2027-01-01 新增 elish 專屬 `18-no-native-ufs-personality.patch`（移除早期 `NativeUfs` personality），CI run `53082616092` 已套用並編譯成功。
- `package/BootRamoops.c` 取 pipa 12-30 通用 bring-up 改進（`msg_busy`、SPMI warm reset、halt/panic → fastboot、PON 診斷、`ramoops-quiet` 顯式覆寫 `pipa-perf`），但保留 elish 預設 quiet off 與 telemetry 週期；未引入 elish pinned 驅動不存在的 pipa 計數器符號。
- 保留 elish 目前較新或客製的 SwPac、Wi-Fi/Airport、LegacyDisplayProbe、BootWatchdogPolicy、GpuProbe、顯示建置流程與 `board.toml`；pipa-only 驅動未引入。其餘 pipa-lyon 改進列於拼裝紀錄的延後清單。
- 離線驗證：`scripts/check-elish-macos27.py` 全部離線檢查通過（ADT、SW-PAC Tier 1 指令/容器/rootfs、XNU 190/190、`elish-uefi` 4/4）；rootfs 測試已加入 Windows 無 symlink 權限的相容處理，上層 `elish-uefi` 已補齊 `DXE.inc`。完整編譯仍需 `macos-26` CI 或真 Mac；c11 host tests 在無 clang 的 Windows 為 SKIP。
- CI（`.github/workflows/macos-build.yml`）：`PRIVATE_REPO_TOKEN` 未設定或私有韌體下載失敗時，GPU／觸控／藍牙韌體下載改為 warning 並繼續，可產出 kernel-only `kernel.macho`（需勾選 `upload_kernel_artifact` 才上傳成 artifact）；完整映像與硬體支援仍需該 token。

## 2027-01-01 GPU addon 輸入準備（離線）

- **a650 韌體（不進 Git）**：`.cache/firmware/` 已備妥 `gpu/a650_gmu.bin`（41,548 B，`df79fa84…`，linux-firmware `@9a2a3333`，與 elish 原廠 ROM 一致）、`linux-firmware/a650_sqe.fw`（31,964 B，`c863ceac…`，v0x112）、`gpu/a650_zap.elf`（13,964 B，`d6cc281b…`，Xiaomi 簽章，TheMuppets `sm8250-common@2d73e054`，與 IXNDR elish vendor 相同）；備選 `alt/a650_sqe_vendor_elish.fw`（31,632 B，`b4c27420…`，v0x093）與 `alt/a650_zap_alioth.elf`（`ca61b06e…`）。elish ROM 的 zap 雜湊 `8bc1fa86…` 尚無公開候選相符（平板 fastboot `fetch vendor` 逾時），仍待原廠 vendor 分區。
- **CI 內嵌韌體**：commit `90c63e7` 讓 `.github/workflows/macos-build.yml` 在私有 `elish-a650-fw` release 不可用時，改以固定公開來源下載 a650 GMU/SQE/ZAP（皆校驗 sha256）並設定 `ELISH_GMU/SQE/ZAP_FIRMWARE`，下一次 CI 內核將嵌入 Adreno 650 驅動、GpuProbe、AGXAccelerator 與韌體，不再是 weak fallback。
- **GPU addon bundle**：`.cache/gpu/` 已放 legacy AdrenoMetal+Turnip（取自 `DevEslam1/UniXNU-pipa-macos27` run 10 artifact；可執行檔內嵌 CDHash `7011a74a…`、Turnip `7b76d096…`，`codesign --verify --strict` 通過）、合併後的 NGPUADD2 `gpu-addon-elish.bin`（8,937,272 B，`a15ad30c…`，7 entries：`bootshim/apfs_boot_util`＋`GPUBundles/NativeAdrenoMetal.bundle` 5 檔＋`NativeAdrenoMetal.publish`）與 5-module owner trust cache `trustcache-gpu.bundle`（451,392 B，`d764ce4b…`，原 4 modules 逐位元不變，新 module 加入上述兩個 CDHash）。NativeMetal V2 bundle（CDHash `623458c6…`）暫留 `.cache/gpu/NativeMetalV2/`，需先補 Adreno650 kernel ABI Methods 17–21。
- **離線打包驗證**：以既有 `kernel-v4`（尚未含嵌入韌體與 AGXAccelerator）跑 `./unixnu build payload` 與 `bootimg`，產生 46 項參數（44 項＋`gpu-addon=1 pipa-gpu=12`，808 B）的 `boot-macos27-gpu-prep.img`（191,320,064 B，`2901a101…`，payload `941de766…`）；FAT 內 `kernel.macho.gpuaddon` 與 `kernel.macho.trustcache` 雜湊核對通過。此步驟只驗證打包，尚未上機；下一步需以更新後的 CI 重建含韌體內核後重打包並 RAM-only 開機。

## 已在本机通过的验证

运行 `python3 scripts/check-elish-macos27.py` 可复现全部离线测试：

- `make-elish-macos-adt.py --macos-identity --verify` 生成并校验 `Mac17,11` / `xiaomi,elish` 设备树（`17,988` 字节）
- `make-elish-macos-adt.py --ipad-identity --verify` 生成并校验 `iPad7,1` / `xiaomi,elish` 设备树（`13,452` 字节）
- Tier 1 静态 ARM64e PAC/LRCPC/PSTATE 重写器与 rootfs 管线（15 + 3 项测试）
- Tier 2/Tier 3 软件 PAC C11 宿主机测试（使用本机 Apple Clang 21 `-std=c11 -O2 -Wall -Wextra -Werror` 编译并运行通过）
- **完整 `xnu-12377.121.6` 补丁实测应用：`190 / 190` 通过，0 失败**（基于固定提交 `ac9718fb1af618d5ce8678d0dc6e8a58f252216f`；`pipa` 12-30 合併後新增 `15`/`16`/`17` 並更新 `03`/`07`，保留 elish `12`/`13`/`14`；2027-01-01 另新增裝置補丁 `18-no-native-ufs-personality.patch`，CI run `53082616092` 已套用成功）
- `elish` 硬件驱动已归档到 `drivers/ShengUfs/` 与 `package/elish-hw/`（NT36523 触摸、PM8150 按键、KTZ8866 背光、QCA6390 射频、Adreno 650 GMU）
- 已提供 GitHub Actions `macos-26` Apple Silicon 云端构建工作流 `.github/workflows/macos-build.yml`（可替代本机安装完整 Xcode）

## 静态审计发现的上游 `elish-uefi` 注意事项

- `elish-uefi/Platforms/Xiaomi/elishPkg/elish.fdf` 第 100 行仍引用 `pipa/AcpiTables.inf`（上游 WIP）
- `elish-uefi/Resources/Configs/elish.toml` 写的是 `pagesize=2048 / base=0x10000000 / tags_offset=0x100`，而真机跑通的 `UniXNU-elish/board.toml` 用的是 `pagesize=4096 / base=0 / tags_offset=0x1e00000`；打包 `boot.img` 时以真机参数为准并核对 ABL 返回结果

## 距离完整可上机 `boot.img` 的剩余阻塞项

1. **宿主机工具链**（已在本机 macOS 27.3.1 / arm64 补齐）：Xcode 27.3、Homebrew `llvm`/`lld` 23.1.8、`dtc` 1.8.1、`mtools` 4.0.51、Python 3.14.8；`./unixnu build firmware`、`build payload`、`bootimg` 均已在本机跑通，产出 `out/bootimg-m1/boot-macos27-m1.img`（2027-01-01，详见 `docs/MERGE-2026-12-31.md`），并已于 2027-01-01 以 `fastboot boot` RAM-only 在实机上启动到核心 verbose 文字主控台与 `IOFindBSDRoot`。
2. **外部输入文件**：
   - `UniversalMac_27.3_26C5035r_Restore.ipsw`（已在本机从远端 IPSW 抽出 OS/SystemOS/App 镜像并打包为 `SHNGROOT` 根卷 `out/elish/.../userdata/userdata-root.img`（17,466,130,432 bytes，sha256 `221d18c7…`，已写入平板 userdata）、3-module trust cache（`002db2e6…`，另加 owner shim CDHash 得 4-module `9d54861f…`）与 60 GiB Data seed `out/elish/.../runtime/data.dbr`（19,882,128 bytes，sha256 `003099c5…`，volume UUID `43FA62F8-…`）；均不随 Git 分发）
   - `elish` 原厂 `Binaries/elish/` 已由本机连接实机 `xbl_a` 抽出（不随 Git 分发）；`elish.dtb` 由实机 `/sys/firmware/fdt` 清空 `/chosen` 后以 `dtc` 重编译（939,904 bytes）
   - 完整功能的 GPU（a650）／触控（NT36523）／QCA6390 Wi-Fi 与蓝牙固件仍来自私有仓库，尚未嵌入；其中 GPU a650 韌體已於 2027-01-01 備妥公開固定來源 fallback（見上），下一次 CI 內核即可嵌入，觸控與射頻韌體仍待私有來源
3. **代码适配待补齐**（继承自 `UniXNU-pipa-macos27` 已知待办）：
   - `build-gop-legacy-display.py` 目前仍是 iPadOS 17.7.11 绑定，需要从 `26C5035r` kernelcache 生成 macOS 27 类绑定
   - 2027-01-01 首次真机 `fastboot boot` 已验证自编译 UEFI、UniXNU 菜单、ELISHESP payload、DarwinBoot 与 ARMv8.2-A 软件 PAC 的 `arm64e` macOS 27.3 核心可跑到 BSD init／`IOFindBSDRoot`；当时 M1 的 16 项参数缺 `native-ufs-root=1`，`NativeUfs` 未在早期 IOKit 配对时注册（日志 `Couldn't alloc class "NativeUfs"`），`NativeRamBlock start=0`，且 userdata 仍是 Android、没有 macOS OS 卷，所以停在等根卷。随后 commit `6c0edce` 已修正 `NativeUfs` 注册（补丁 `18` + glue 直接创建/启动 `NativeUfs`、`NativeRamBlock`）并把 M1 参数补到 18 项，新 `boot.img`（`e341135a…`）已于 2027-01-01 11:58 再次 RAM-only 上机：日志显示 `NativeUfs: no valid root manifest in userdata (status 1, magic 0831a27a 48d138ba)` 与 `PipaSourceStorage: NativeUfs platform=1 class=1 init=1 probe=1 attach=1 start=0`，即 UFS host bring-up 与 GPT 搜索已在真机执行并因 userdata 仍为 Android 而 soft-fail；`NativeRamBlock` 为 `class=1 init=1 attach=1 start=0`；2027-01-01 傍晚第 4–7 次 RAM-only 上机使用 21 项 M1 参数（加 `apfs-boot-shim=1`、`sheng-data-persist=2`、`data-reset=1`）与已写入 userdata 的根卷：第 4 次根卷挂载后缺 Data seed panic（`offline scratch Data mount failed: 2`）；第 5 次 Data 以 60 GiB `isBig` 挂载但写入回 errno 16（`cluster_push() failed with 16`、`materialize-library-apple: err=16`）；第 6 次持久 store 生效、launchd 启动（`Darwin Bootstrapper Version 7.0.0`），但 Apple `apfs_boot_util` 的 `mount_by_role` 失败致 `mount-phase-1` SIGABRT；第 7 次加入 owner `apfs_boot_util` shim（`NGPUADD2` addon `b12cd9bd…` + trust cache 第 4 module）后进入使用者空间（`com.apple.Foundation.plutil`、`disk1 xid 145` APFS 交易统计），无 panic，主控台被 DYLD shared region unnest 讯息占满，GUI／WindowServer 尚未确认；其後 2027-01-01 21:02–21:29 以本機 44 項參數（加 no-lc=1、pipa-panic-restart-after=0、pipa-wd=0）與 sheng-data-persist=2（無 data-reset=1）完成第 8–9 次 RAM-only 上机：root5（08bb506f…）未拍到即回 fastboot；root6（5ee9b96b…）停在主控台并显示 AMFI Launch Constraint Violation 阻挡 WindowServer；root7（35533891…，no-lc=1）WindowServer 已 exec（pid 147）且 loginwindow 等行程运行，但 WindowServer 仍以 SIGABRT 退出（console 仅见 [ws-insns]，crash 行只写入 ramoops），GUI 未出现，GPU／Metal addon（Adreno 650＋NativeMetal）仍未构建；2027-01-01 22:07 第 10 次 RAM-only 上机（`root8`，`a6702133…`，commit `a629bbe` 将 `crash:` 行镜射到主控台，CI run 53147782460）的照片 11 读到 `[xnu] crash: p148 WindowServer sig6 PC18fbd5658 LR18fc11960 E0 F0 +f684000 bt 18fca54ac 191f63f34 194c335a0 194c1c624 191ebc2fc 194c335a8 194c1c624 191ebb10c 192113cac 191df9d78 180ee97c8 18fb3cf90`，以 26C5035r dyld shared cache 符号化后为 WindowServer 在 `WSSystemCanCompositeWithMetal` 因没有 Metal 设备而 abort，GUI 仍未出现
   - 首次启动日志显示 NVRAM 控制器缺失（`IONVRAMCHRPHandler.cpp:serializeVariables:633 - No _nvramController`），`IOSetRecoveryBoot` 写 `boot-picker-bringup-reason` 失败；commit `97b7ba2` 已补上 RAM 后备的 `ElishNvramController`（`IONVRAMController` 子类，8192-byte 单 bank，`scripts/build-elish-ufs.py` 生成并在 `postModLoad` 后 attach/register 到平台专家装置，再调用一次 `IODTNVRAM::sync()`），CI run `53087546919` 重建内核，本机重打包 `boot-macos27-m1.img`（`95dbd02b…`）并于 2027-01-01 12:59 RAM-only 上机验证：主控台显示 `PipaSourceStorage: ElishNvramController platform=1 class=1 init=1 attach=1 start=1 registered=1 nvram=1 sync=0` 与 `[Subsystem: nvram] [Event: sync] completed with ret=00000000`，`IOFindBSDRoot` 逾时后进入预期的 `Reboot into Recovery (this panic is expected) @IOKitBSDInit.cpp:734`；该 bank 仅存于内存，重启不保留
4. **ChatGPT 旧版私有附件**（可选）：
   - 会话里的 `elish-adt-v0.1.zip` ~ `elish-xnu-lab-v0.8.zip` 位于你的私人 ChatGPT Library，本机无法直接拉取；若需要合并其中内容，下载后放到本工作区即可。

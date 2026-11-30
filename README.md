# 环境音（ambience）

Yay 圆屏上的环境声（Yaykit 扩展固件）。声音从 `https://file.tikpal.io/Ambient/` 下载到 TF 卡，之后离线可用。

- 进来先听预览：左右滑换声音，轻触中间的 Yay 进入播放。
- 播放页：边缘环是剩下的时间，轻触停下回到预览。时长在预览页沿边缘转动调（5 分钟到 2 小时）。
- 到时间后声音淡出，自动回到 Yay。
- 侧键：预览页短按息屏，播放页短按停下；双击开应用环回 Yay。

| 文件 | 是什么 |
|---|---|
| `main/library.c` | 资源清单的规则：id 能不能当文件名、要下载哪些、要删哪些（纯 C，主机测试） |
| `main/manifest.c` | 清单的 JSON 读写（cJSON） |
| `main/ogg_opus.c` | 读 Ogg Opus 文件的 Opus 包，单声道（纯 C，主机测试） |
| `main/session.c` | 时长、倒计时、拨盘的档位（纯 C，主机测试） |
| `main/fetch.c` | HTTPS 下载：边下边算 SHA-256，对不上就不要 |
| `main/sync.c` | 卡上缺声音时和服务器对一次：下新的、换掉改了的、删掉不要的；断了下次接着下 |
| `main/player.c` | 一个任务把 Opus 包喂给扬声器，循环播放 |
| `main/ui.c` | 预览页、播放页、边缘环、侧键 |
| `main/store.c` | 经 `yaykit_tf` 拿卡（`store_mount`）、文件放哪（`AMB_SOUNDS`）、离开时停写、NVS |

## 资源

清单是 `https://file.tikpal.io/Ambient/manifest.json`：

```json
{"version": 1, "sounds": [
  {"id": "rain", "size": 123456, "sha256": "<64 位小写十六进制>",
   "name": {"zh": "雨声", "en": "Rain"}}
]}
```

每个声音的文件是 `<id>.opus`（Ogg Opus，单声道，任意码率）。SHA-256 和字节数对不上的文件不会被保留。

## 存储

TF 卡只经开发包的 `yaykit_tf`（开发包 1.10 起，审核规则 F-08）：开机时 `yk_tf_acquire()` 拿住卡，应用开着就一直拿着；声音放在应用自己的目录 `apps/ambience/sounds/`（`yk_tf_path("sounds/…")` 拼路径，代码里不写 `/sdcard`）。

- `manifest.json`：已经下好、核过的声音；`server.json`：上次从服务器读到的完整清单，下没下齐对照它判断，所以中途断了下次打开接着下。
- 插电脑当 U 盘时 `apps/` 是隐藏、只读的，从电脑上拷不进去；只能联网下载，开发时也可以用 `tools/push_sounds.py` 经 USB 推（开发包 1.13 下串口收快了会丢字，很慢）。
- 0.1.8 及以前的版本放在卡根目录的 `ambience/sounds`（更早是 `ambient/`），新版不读也不碰，换版本后会重新下载一次。

## 还没接通的

- **资源清单**：`https://file.tikpal.io/Ambient/manifest.json` 已上传到 R2（`Ambient/`）。没有清单就没有声音。

## 内存

- **下载声音时**（第一次打开，或者卡上缺声音时）：内部 RAM 从 ready 起最低约 44,000 字节（`./kit info` 的 `heap.internalMinSinceReady`，0.1.9 在测试机上下载时量了两次：45,535、44,235），在 40,000 的底线以上、60,000 以下。
- **为什么低于 60,000**：
  - Wi-Fi 驱动的收发缓冲要放内部 RAM（射频 DMA 要用），已经比默认少：静态收缓冲 10 个、发送缓存 16 个；
  - 下载时开着一条 HTTPS 连接；TLS 和 Wi-Fi、lwIP 的大缓冲已经放进 PSRAM（`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`、`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`），剩下的那部分只能在内部 RAM；
  - 起 Wi-Fi 那一下有一个 6 KB 栈的临时任务：`yk_wifi_start()` 要读 NVS，不能在 PSRAM 栈上调（开发包 1.13）；
  - 读写卡时 `yaykit_tf` 另占约 5 KB。
- **声音齐了以后**：不联网，内部 RAM 宽裕得多（0.1.8 量的是 108,635）。

## 开发

```bash
./kit build              # 编译，再跑主机测试
./kit install --slot 2   # 写进测试圆屏的位置 2（会替换那里的应用）
./kit logs               # 看日志；./kit snap 截图，./kit heap 看内存
./kit build --release    # 提交用的那份
```

- `devkit/` 是开发包（git 子模块），钉在一个版本上，别改它。
- 主机测试：`test/run.sh`（清单、Ogg、时长的规则；清单的 JSON 测试需要 ESP-IDF 的 cJSON）。

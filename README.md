# sbpipe

Character device kiểu pipe (phát triển từ `simplebuf`), tạo hai thiết bị
`/dev/sbpipe0` và `/dev/sbpipe1`. Bài tập lớn môn Lập trình điều khiển thiết bị.

## Nền tảng đã dùng

QEMU ARM64 `virt`, 4 CPU, kernel 5.15.163 build từ mã nguồn với
`CONFIG_KASAN`, `CONFIG_PROVE_LOCKING`, `CONFIG_DEBUG_ATOMIC_SLEEP`.

## Các file

| File | Nội dung |
| --- | --- |
| `sbpipe.c` | Driver |
| `test_sbpipe.c` | Bộ test C (TC01 đến TC10, TC12 đến TC14) |
| `run_tests.sh` | Nạp module, chạy toàn bộ test, TC11, TC15 (dmesg), trả về 0 nếu đạt hết |
| `Makefile` | Build module và test |

## Biên dịch (trên máy host, biên dịch chéo)

```sh
make KDIR=/duong/dan/linux-arm64        # tạo sbpipe.ko và test_sbpipe
make bug KDIR=/duong/dan/linux-arm64    # tạo sbpipe_bug.ko (cố ý bỏ lock)
```

Biến `ARCH` và `CROSS_COMPILE` mặc định là `arm64` và `aarch64-linux-gnu-`.
Với Ubuntu x86-64 thì dùng `make ARCH=x86 CROSS_COMPILE= KDIR=/lib/modules/$(uname -r)/build`.

## Chạy test

Chép `sbpipe.ko`, `sbpipe_bug.ko`, `test_sbpipe` và `run_tests.sh` vào initramfs
rồi boot QEMU với `-smp 4`. Trong máy ảo:

```sh
/run_tests.sh                       # bản chính thức, stress mặc định 60 giây
/run_tests.sh /sbpipe_bug.ko 20     # bản cố ý bỏ lock, kỳ vọng có test FAIL
```

Tham số module: `insmod sbpipe.ko capacity=4096` (từ 64 đến 1048576 byte).

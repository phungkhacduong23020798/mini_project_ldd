# mini_project_ldd — sbpipe

Character device FIFO cho bài cuối kỳ ELT3297. Module phát triển từ Lab4/Ex2, theo mẫu đăng ký hai minor trong Lecture9/step12.c. Mỗi node có FIFO, mutex, bộ đếm file mở để ghi và hai wait queue riêng.

## Build trên Ubuntu

Bản đã kiểm tra dùng Ubuntu x86-64, kernel 7.0.0-44-generic, headers cùng release và GCC 13.3.0 (Ubuntu 13.3.0-6ubuntu2~24.04.1). Chọn compiler đúng bản trong PATH để Kbuild không báo khác phiên bản. Nếu build cho kernel khác, truyền KDIR=/đường/dẫn/kernel/build.

```sh
make CC=x86_64-linux-gnu-gcc-13 W=1
make CC=x86_64-linux-gnu-gcc-13 W=1 control
make tests
modinfo -F vermagic ./sbpipe.ko
```

## Chạy

Dùng Ubuntu VM có ít nhất hai CPU. Khi build ngoài guest, chuyển sbpipe.ko, run-tests.sh, tests/{functional,stress} và tests/control/sbpipe.ko vào guest, giữ cấu trúc thư mục. Suite yêu cầu bash, coreutils, util-linux, kmod, udev/devtmpfs và quyền root trong guest.

```sh
sudo ./run-tests.sh
```

Script tự nạp/gỡ module, từ chối chạy nếu module đã được nạp từ trước. Mã 0 nghĩa là các phép kiểm tra bản chuẩn đạt, bản đối chứng bị phát hiện bởi đúng test và kernel log trong lượt chạy không có dấu hiệu oops, BUG hay WARNING. Mỗi lần chạy sinh thư mục run-* mới. Trong đó tests.log là stdout/stderr của suite, control.log là lỗi mong đợi của bản đối chứng, dmesg-test.log là log trong cửa sổ test và dmesg-full.log là toàn bộ kernel log cuối lượt chạy.

Nếu thao tác thủ công, dùng `sudo insmod ./sbpipe.ko capacity=128`, sau đó đóng mọi file đang mở trước khi `sudo rmmod sbpipe`. Mặc định capacity=4096. Driver từ chối giá trị dưới 64 để mọi yêu cầu ghi nguyên tử hợp lệ có thể hoàn tất. Bản đối chứng chỉ được tạo bởi target control. Sau khi reader thức dậy, biến thể bỏ qua mutex_lock_interruptible. Cờ held của lần gọi vẫn false; driver ghi thông báo vào dmesg và trả EIO trước khi đọc FIFO. T15 chỉ đạt khi ca wake-read thất bại đúng thông báo và kernel log xác nhận bỏ bước lấy mutex.

## Môi trường ghi nhận

Build trên Ubuntu VMware. Kiểm thử trên Ubuntu 24.04 x86-64 trong QEMU/TCG, 2 vCPU, kernel Ubuntu 7.0.0-44-generic từ gói linux-image cùng phiên bản với máy build. Guest khởi động rootfs lab ở chế độ snapshot. Xem báo cáo PDF và thư mục evidence để đối chiếu các kết quả.

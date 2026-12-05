# gtavc-android-mod-so (`libMyMod.so`)

Thư viện động C++ Android NDK (`armeabi-v7a`, API 21+) dành cho *GTA: Vice City* Android (`com.rockstargames.gtavc` / `libGTAVC.so`), phát hành tệp `libMyMod.so` trần trên GitHub Releases để gắn trực tiếp bằng **MT Manager**.

> **Lưu ý bản quyền:** Kho mã nguồn này chỉ chứa mã nguồn C++/Java mở và quy trình biên dịch CI — tuyệt đối không chứa bất kỳ tệp `.apk` hay `.obb` bản quyền nào của Rockstar Games.

## Tính năng chính
- **Quét ký hiệu động `.dynsym` + `dlsym`** tương thích đa phiên bản (`v1.09` – `v1.12`), luôn kiểm tra `nullptr` trước khi gọi/hook và xuất báo cáo ra `/storage/emulated/0/Android/data/com.rockstargames.gtavc/files/mymod_symbols.log`.
- **Phụ đề nổi Tiếng Việt chuẩn Android (`TextView`) & Lồng tiếng tự động (`TextToSpeech` `vi-VN`)**: Không can thiệp vào `CFont` OpenGL 3D nên chữ sắc nét 100% Unicode, có bóng đổ trên nền bán trong suốt `0x99000000`.
- **Menu Mod Tiếng Việt (4 chạm trong 600ms)**: Cộng tiền tùy chỉnh + `+10.000$`, Bất tử (nhân vật & xe), Vô hạn đạn, Cấp tất cả súng, Gọi xe phân nhóm đầy đủ ID `130`–`236`, Hoàn thành nhanh nhiệm vụ, bật/tắt riêng Phụ đề nổi và Lồng tiếng Việt.
- **Vòng tròn chọn súng GTA V**: Nhấn giữ vùng góc trên bên phải màn hình (> 200ms) để mở vòng tròn súng giữa màn hình và làm chậm thời gian (`0.25x`), kéo chọn vũ khí và thả tay để trang bị (`1.0x`).

## Cách gắn vào APK bằng MT Manager
1. Tải tệp `libMyMod.so` từ mục **Releases** (`latest-so`).
2. Mở APK *GTA: Vice City* bằng **MT Manager** → thêm `libMyMod.so` vào thư mục `lib/armeabi-v7a/`.
3. Trong `classes.dex` tại `Activity` khởi chạy của game (ví dụ `GTAVC.onCreate`), thêm lời gọi `System.loadLibrary("MyMod")` (smali: `const-string v0, "MyMod"` + `invoke-static {v0}, Ljava/lang/System;->loadLibrary(Ljava/lang/String;)V`), ký lại APK và cài đặt.

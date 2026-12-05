#include "gtavc_vi_translator.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

struct PairEntry {
    const char* en;
    const char* vi;
};

std::string toLowerAscii(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::string trimWhitespace(const std::string& s) {
    size_t start = 0;
    while (start < s.size() &&
           (s[start] == ' ' || s[start] == '\t' || s[start] == '\n' || s[start] == '\r')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\n' || s[end - 1] == '\r')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string collapseSpaces(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool prevSpace = false;
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!prevSpace && !out.empty()) {
                out.push_back(' ');
                prevSpace = true;
            }
        } else {
            out.push_back(c);
            prevSpace = false;
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

// Detects if text already contains multi-byte UTF-8 Vietnamese diacritics.
bool containsVietnameseUtf8(const std::string& s) {
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        // Vietnamese UTF-8 characters fall in 0xC3..0xC6 (Latin-1/Ext) or 0xE1 0xBA/0xBB (Latin Extended Additional)
        if (c == 0xE1 && i + 2 < s.size()) {
            unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            if (b1 == 0xBA || b1 == 0xBB) return true;
        }
        if ((c == 0xC4 || c == 0xC6) && i + 1 < s.size()) {
            return true;
        }
    }
    return false;
}

std::string normalizeLookupKey(const std::string& s) {
    std::string low = toLowerAscii(s);
    std::string out;
    out.reserve(low.size());
    bool prevSpace = false;
    for (unsigned char c : low) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '\'' || c == '$') {
            out.push_back(static_cast<char>(c));
            prevSpace = false;
        } else if (c == ' ' || c == '\t' || c == '-' || c == '_' || c == '/' || c == '\n') {
            if (!prevSpace && !out.empty()) {
                out.push_back(' ');
                prevSpace = true;
            }
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool isWordChar(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '\'' || c >= 0x80;
}

// Uppercase first ASCII letter (UTF-8 multi-byte Vietnamese starts are preserved as-is if already uppercase)
void capitalizeFirstLetter(std::string& s) {
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == ' ' || c == '"' || c == '(' || c == '[' || c == '-') continue;
        if (c >= 'a' && c <= 'z') {
            s[i] = static_cast<char>(c - 'a' + 'A');
        }
        break;
    }
}

// --- Layer 1: Exact GTA: Vice City Mission / HUD / Cutscene / Help Dictionary ---
const PairEntry kExactLines[] = {
    // Big Messages & System Status
    {"mission passed", "HOÀN THÀNH NHIỆM VỤ!"},
    {"mission failed", "NHIỆM VỤ THẤT BẠI!"},
    {"wasted", "BẠN ĐÃ BỊ HẠ!"},
    {"busted", "BẠN ĐÃ BỊ CẢNH SÁT BẮT!"},
    {"passed", "HOÀN THÀNH!"},
    {"failed", "THẤT BẠI!"},
    {"out of time", "HẾT THỜI GIAN!"},
    {"time's up", "HẾT GIỜ!"},
    {"cheat activated", "ĐÃ KÍCH HOẠT MÃ LỆNH!"},
    {"weapon cheat", "ĐÃ NHẬN BỘ VŨ KHÍ!"},
    {"health cheat", "ĐÃ HỒI ĐẦY MÁU!"},
    {"armour cheat", "ĐÃ HỒI ĐẦY GIÁP!"},
    {"armor cheat", "ĐÃ HỒI ĐẦY GIÁP!"},
    {"wanted level up", "TĂNG MỨC TRUY NÃ!"},
    {"wanted level down", "GIẢM MỨC TRUY NÃ!"},
    {"property acquired", "ĐÃ MUA TÀI SẢN THÀNH CÔNG!"},
    {"asset completed", "ĐÃ HOÀN THÀNH NHIỆM VỤ TÀI SẢN!"},
    {"rampage passed", "HOÀN THÀNH THỬ THÁCH ĐẠI NÁO!"},
    {"rampage failed", "THỬ THÁCH ĐẠI NÁO THẤT BẠI!"},
    {"rampage", "THỬ THÁCH ĐẠI NÁO!"},
    {"insane stunt bonus", "THƯỞNG PHA NHÀO LỘN ĐIÊN RỒ!"},
    {"double insane stunt bonus", "THƯỞNG NHÀO LỘN KÉP ĐIÊN RỒ!"},
    {"triple insane stunt bonus", "THƯỞNG NHÀO LỘN BA LẦN ĐIÊN RỒ!"},
    {"unique stunt bonus", "THƯỞNG CÚ NHẢY ĐỘC NHẤT!"},
    {"unique stunt completed", "HOÀN THÀNH CÚ NHẢY ĐỘC NHẤT!"},
    {"stunt bonus", "THƯỞNG NHÀO LỘN!"},
    {"new record", "KỶ LỤC MỚI!"},
    {"race won", "CHIẾN THẮNG CUỘC ĐUA!"},
    {"first place", "HẠNG NHẤT!"},
    {"second place", "HẠNG NHÌ!"},
    {"third place", "HẠNG BA!"},
    {"good citizen bonus", "THƯỞNG CÔNG DÂN TỐT!"},
    {"vigilante mission", "NHIỆM VỤ CẢNH SÁT TRỪ GIAN"},
    {"paramedic mission", "NHIỆM VỤ XE CỨU THƯƠNG"},
    {"firefighter mission", "NHIỆM VỤ LÍNH CỨU HỎA"},
    {"taxi driver mission", "NHIỆM VỤ TÀI XẾ TAXI"},
    {"pizza boy mission", "NHIỆM VỤ GIAO PIZZA"},
    {"hidden package found", "ĐÃ TÌM THẤY GÓI HÀNG BÍ MẬT!"},
    {"game saved", "ĐÃ LƯU TIẾN TRÌNH TRÒ CHƠI!"},

    // Districts & Landmarks (Zone names)
    {"vice city", "Thành phố Vice City"},
    {"vice beach", "Bãi biển Vice"},
    {"ocean beach", "Bãi biển Ocean Beach"},
    {"washington beach", "Bãi biển Washington"},
    {"vice point", "Khu Vice Point"},
    {"starfish island", "Đảo Starfish"},
    {"prawn island", "Đảo Prawn"},
    {"leaf links", "Sân Golf Leaf Links"},
    {"downtown", "Trung tâm Downtown"},
    {"little havana", "Khu Little Havana"},
    {"little haiti", "Khu Little Haiti"},
    {"viceport", "Cảng Viceport"},
    {"escobar international", "Sân bay Quốc tế Escobar"},
    {"escobar international airport", "Sân bay Quốc tế Escobar"},
    {"fort baxter air base", "Căn cứ Không quân Fort Baxter"},
    {"vice city mainland", "Đất liền Vice City"},
    {"malibu club", "Câu lạc bộ Malibu"},
    {"the malibu", "Câu lạc bộ Malibu"},
    {"pole position club", "Câu lạc bộ Pole Position"},
    {"vercetti estate", "Dinh thự Vercetti"},
    {"ocean view hotel", "Khách sạn Ocean View"},
    {"kaufman cabs", "Hãng Taxi Kaufman"},
    {"sunshine autos", "Showroom Xe Sunshine Autos"},
    {"print works", "Xưởng In Tiền Print Works"},
    {"interglobal films", "Hãng Phim InterGlobal"},
    {"film studio", "Phim trường"},
    {"the boatyard", "Xưởng Tàu Thuyền"},
    {"cherry popper ice cream factory", "Nhà máy Kem Cherry Popper"},
    {"north point mall", "Trung tâm Thương mại North Point"},
    {"washington mall", "Trung tâm Thương mại Washington"},
    {"ammu nation", "Cửa hàng Súng Ammu-Nation"},
    {"pay 'n' spray", "Gara Sơn Xe Pay 'n' Spray"},
    {"pay n spray", "Gara Sơn Xe Pay 'n' Spray"},

    // Storyline & Iconic Intro / Early Missions Dialogues
    {"in the beginning", "Khởi đầu tại Vice City"},
    {"an old friend", "Người bạn cũ"},
    {"the party", "Bữa tiệc trên du thuyền"},
    {"back alley brawl", "Cuộc ẩu đả trong hẻm tối"},
    {"jury fury", "Đe dọa bồi thẩm đoàn"},
    {"riot", "Cuộc bạo loạn công nhân"},
    {"four iron", "Gậy đánh golf số 4"},
    {"demolition man", "Chuyên gia phá hủy"},
    {"two bit hit", "Phi vụ thanh trừng"},
    {"the chase", "Cuộc truy đuổi trên mái nhà"},
    {"phnom penh '86", "Chiến dịch Phnom Penh '86"},
    {"the fastest boat", "Chiếc ca-nô nhanh nhất"},
    {"supply & demand", "Cung và cầu"},
    {"death row", "Giải cứu Lance ở bãi phế liệu"},
    {"rub out", "Thanh toán Ricardo Diaz"},
    {"shakedown", "Thu tiền bảo kê trung tâm thương mại"},
    {"bar brawl", "Ẩu đả quán bar"},
    {"cop land", "Đánh bom giả dạng cảnh sát"},
    {"keep your friends close", "Giữ bạn bè ở gần..."},
    {"i poke my head out of the gutter for one freakin' second and fate shovels shit in my face",
     "Tôi vừa mới ngoi đầu lên khỏi vũng bùn một giây thôi mà số phận lại hất cứt vào mặt tôi!"},
    {"go get some sleep", "Đi ngủ một giấc đi."},
    {"what are you gonna do", "Anh định sẽ làm gì bây giờ?"},
    {"i'll drop by your office tomorrow and we can start sorting this mess out",
     "Ngày mai tôi sẽ ghé văn phòng của anh, rồi chúng ta sẽ bắt đầu dọn dẹp mớ hỗn độn này."},
    {"this is the last dance for lance vance", "Đây là điệu nhảy cuối cùng của Lance Vance!"},
    {"tommy vercetti remember the name", "Tommy Vercetti! Hãy nhớ lấy cái tên đó!"},
    {"hey tommy", "Này Tommy!"},
    {"hey ken", "Này Ken!"},
    {"no problem", "Không thành vấn đề!"},
    {"you're dead", "Mày tiêu đời rồi!"},
    {"get out of the car", "Bước ra khỏi xe ngay!"},
    {"get in the car", "Lên xe ngay!"},
    {"get back in the car", "Quay lại lên xe ngay!"},
    {"get back in the vehicle", "Quay lại phương tiện ngay!"},
    {"get back on the bike", "Quay lại lên xe máy ngay!"},
    {"get back in the boat", "Quay lại thuyền ngay!"},
    {"get back in the helicopter", "Quay lại trực thăng ngay!"},
    {"lose the cops", "Hãy cắt đuôi cảnh sát!"},
    {"lose your wanted level", "Hãy xóa mức truy nã của bạn!"},
    {"get to a pay 'n' spray", "Hãy lái xe đến gara Pay 'n' Spray để sơn lại xe và cắt đuôi cảnh sát!"},
    {"the car is wrecked", "Chiếc xe đã bị phá hủy!"},
    {"the vehicle is wrecked", "Phương tiện đã bị phá hủy!"},
    {"the boat is wrecked", "Chiếc thuyền đã bị phá hủy!"},
    {"the helicopter is wrecked", "Chiếc trực thăng đã bị phá hủy!"},
    {"you destroyed the vehicle", "Bạn đã phá hủy phương tiện nhiệm vụ!"},
    {"you killed lance", "Bạn đã khiến Lance tử vong!"},
    {"lance is dead", "Lance đã chết!"},
    {"mercedes is dead", "Mercedes đã chết!"},
    {"diaz is dead", "Ricardo Diaz đã bị hạ gục!"},
    {"cortez is dead", "Đại tá Cortez đã tử vong!"},
    {"you left lance behind", "Bạn đã bỏ lại Lance phía sau!"},
    {"go back and pick up lance", "Hãy quay lại đón Lance!"},
    {"go to the hotel", "Hãy đi đến khách sạn Ocean View!"},
    {"go to the ocean view hotel", "Hãy đi đến khách sạn Ocean View!"},
    {"drive to the hotel", "Hãy lái xe đến khách sạn Ocean View!"},
    {"go to ken's office", "Hãy đi đến văn phòng luật sư của Ken!"},
    {"go to the lawyer's office", "Hãy đi đến văn phòng luật sư!"},
    {"go to the club", "Hãy đi đến câu lạc bộ!"},
    {"go to the malibu club", "Hãy đi đến câu lạc bộ Malibu!"},
    {"go to the pole position club", "Hãy đi đến câu lạc bộ Pole Position!"},
    {"go to raphael's clothes shop", "Hãy đi đến cửa hàng quần áo của Rafael!"},
    {"go to the colonel's yacht", "Hãy đi đến du thuyền của Đại tá Cortez!"},
    {"take mercedes to the pole position club", "Hãy đưa Mercedes đến câu lạc bộ Pole Position!"},
    {"go to the pink marker", "Hãy đi vào điểm đánh dấu màu hồng!"},
    {"walk into the pink marker", "Hãy đi bộ vào điểm đánh dấu màu hồng!"},
    {"drive into the pink marker", "Hãy lái xe vào điểm đánh dấu màu hồng!"},
    {"park in the pink marker", "Hãy đỗ xe vào điểm đánh dấu màu hồng!"},
    {"follow the pink blip on the radar", "Hãy đi theo chấm màu hồng trên bản đồ ra-đa!"},
    {"follow the yellow blip on the radar", "Hãy đi theo chấm màu vàng trên bản đồ ra-đa!"},
    {"follow the green blip on the radar", "Hãy đi theo chấm màu xanh lá trên bản đồ ra-đa!"},
    {"you do not have enough money", "Bạn không có đủ tiền!"},
    {"you don't have enough money", "Bạn không có đủ tiền!"},
    {"you cannot afford this", "Bạn không đủ tiền để mua món này!"},
    {"you cannot save your game during a mission", "Bạn không thể lưu trò chơi khi đang làm nhiệm vụ!"},
    {"you can now save your game", "Bây giờ bạn có thể lưu trò chơi tại đây!"},
    {"walk into the cassette icon to save your game", "Đi vào biểu tượng băng cát-xét để lưu trò chơi."},
    {"go to your hotel suite to save your game", "Hãy vào phòng khách sạn của bạn để lưu trò chơi."},
    {"this vehicle is locked", "Chiếc xe này đã bị khóa!"},
    {"the door is locked", "Cánh cửa đã bị khóa!"},
    {"all bridges are now open", "Tất cả các cây cầu sang đảo phía Tây hiện đã mở!"},
    {"severe weather warning", "Cảnh báo thời tiết xấu: các cây cầu tạm thời đóng cửa!"},
    {"press the attack button to fire", "Nhấn nút tấn công để bắn."},
    {"tap to target", "Chạm vào mục tiêu để khóa ngắm."},
    {"use the radar to navigate", "Sử dụng bản đồ ra-đa để định hướng."},
    {"your health is low", "Máu của bạn đang rất thấp!"},
    {"buy health", "Mua máu hồi phục"},
    {"buy armor", "Mua áo giáp chống đạn"},
    {"buy armour", "Mua áo giáp chống đạn"},
};

// --- Layer 2: Multi-word Phrase Glossary (matched longest-first) ---
const PairEntry kMultiWordPhrases[] = {
    // 4+ word idioms & GTA expressions
    {"lose the cops", "cắt đuôi cảnh sát"},
    {"lose your wanted level", "xóa mức truy nã của bạn"},
    {"do not have enough money", "không có đủ tiền"},
    {"don't have enough money", "không có đủ tiền"},
    {"do not have", "không có"},
    {"the gang members", "các thành viên băng đảng"},
    {"the gang member", "thành viên băng đảng"},
    {"gang members", "các thành viên băng đảng"},
    {"gang member", "thành viên băng đảng"},
    {"this property", "tài sản này"},
    {"this vehicle", "phương tiện này"},
    {"this car", "chiếc xe này"},
    {"this boat", "chiếc thuyền này"},
    {"this bike", "chiếc xe máy này"},
    {"this mission", "nhiệm vụ này"},
    {"this area", "khu vực này"},
    {"this weapon", "vũ khí này"},
    {"to buy", "để mua"},
    {"to sell", "để bán"},
    {"to fire", "để bắn"},
    {"to shoot", "để bắn"},
    {"to aim", "để ngắm"},
    {"to jump", "để nhảy"},
    {"to run", "để chạy"},
    {"to sprint", "để chạy nhanh"},
    {"to drive", "để lái xe"},
    {"to enter", "để vào"},
    {"to exit", "để thoát"},
    {"to open", "để mở"},
    {"to close", "để đóng"},
    {"to save", "để lưu"},
    {"to start", "để bắt đầu"},
    {"to stop", "để dừng"},
    {"to kill", "để tiêu diệt"},
    {"to destroy", "để phá hủy"},
    {"to protect", "để bảo vệ"},
    {"to escape", "để trốn thoát"},
    {"to survive", "để sống sót"},
    {"to win", "để chiến thắng"},
    {"on the radar", "trên bản đồ ra-đa"},
    {"pink blip on the radar", "chấm hồng trên bản đồ"},
    {"yellow blip on the radar", "chấm vàng trên bản đồ"},
    {"green blip on the radar", "chấm xanh trên bản đồ"},
    {"red blip on the radar", "chấm đỏ trên bản đồ"},
    {"blue blip on the radar", "chấm xanh dương trên bản đồ"},
    {"out of the car", "ra khỏi xe"},
    {"out of the vehicle", "ra khỏi phương tiện"},
    {"into the car", "lên xe"},
    {"in the car", "trong xe"},
    {"on the bike", "trên xe máy"},
    {"back in the car", "quay lại xe"},
    {"back in the vehicle", "quay lại phương tiện"},
    {"as soon as possible", "càng sớm càng tốt"},
    {"what the hell", "cái quái gì thế"},
    {"what the fuck", "cái quái gì vậy"},
    {"son of a bitch", "đồ khốn nạn"},
    {"piece of shit", "đồ bỏ đi"},
    {"get out of here", "biến khỏi đây ngay"},
    {"get the hell out", "mau rút khỏi đây"},
    {"don't worry about it", "đừng lo về chuyện đó"},
    {"i don't know", "tôi không biết"},
    {"i don't care", "tôi không quan tâm"},
    {"i don't think", "tôi không nghĩ"},
    {"i don't have", "tôi không có"},
    {"i don't want", "tôi không muốn"},
    {"you don't have", "bạn không có"},
    {"you don't need", "bạn không cần"},
    {"we don't have", "chúng ta không có"},
    {"a lot of", "rất nhiều"},
    {"in front of", "ở phía trước"},
    {"next to the", "bên cạnh"},
    {"at the moment", "vào lúc này"},
    {"for a while", "một lúc"},
    {"make sure you", "hãy chắc chắn rằng bạn"},
    {"make sure to", "hãy chắc chắn"},
    {"make sure the", "hãy đảm bảo"},
    {"be careful with", "hãy cẩn thận với"},
    {"be careful", "hãy cẩn thận"},
    {"watch out for", "hãy coi chừng"},
    {"watch out", "coi chừng"},
    {"look out for", "hãy để mắt tới"},
    {"look out", "coi chừng"},
    {"take care of", "hãy xử lý"},
    {"get rid of", "hãy loại bỏ"},
    {"run out of", "hết sạch"},
    {"out of ammo", "hết đạn"},
    {"out of control", "mất kiểm soát"},
    {"pay 'n' spray", "gara Pay 'n' Spray"},
    {"pay n spray", "gara Pay 'n' Spray"},
    {"save your game", "lưu trò chơi của bạn"},
    {"the pink marker", "điểm đánh dấu màu hồng"},
    {"pink marker", "điểm đánh dấu màu hồng"},
    {"yellow marker", "điểm đánh dấu màu vàng"},
    {"red marker", "điểm đánh dấu màu đỏ"},
    {"blue marker", "điểm đánh dấu màu xanh"},
    {"ocean view hotel", "khách sạn Ocean View"},
    {"north point mall", "trung tâm thương mại North Point"},
    {"malibu club", "câu lạc bộ Malibu"},
    {"pole position club", "câu lạc bộ Pole Position"},
    {"vercetti estate", "dinh thự Vercetti"},
    {"starfish island", "đảo Starfish"},
    {"ocean beach", "bãi biển Ocean Beach"},
    {"washington beach", "bãi biển Washington"},
    {"vice point", "khu Vice Point"},
    {"little havana", "khu Little Havana"},
    {"little haiti", "khu Little Haiti"},
    {"sunshine autos", "showroom Sunshine Autos"},
    {"kaufman cabs", "hãng taxi Kaufman"},
    {"print works", "xưởng in tiền Print Works"},
    {"film studio", "phim trường"},
    {"vice city", "Vice City"},
    {"ammu-nation", "cửa hàng súng Ammu-Nation"},
    {"ammu nation", "cửa hàng súng Ammu-Nation"},
    {"police station", "đồn cảnh sát"},
    {"police car", "xe cảnh sát"},
    {"police helicopter", "trực thăng cảnh sát"},
    {"police officer", "sĩ quan cảnh sát"},
    {"police officers", "các sĩ quan cảnh sát"},
    {"swat team", "đội đặc nhiệm SWAT"},
    {"fire truck", "xe cứu hỏa"},
    {"garbage truck", "xe chở rác"},
    {"ice cream", "kem"},
    {"speed boat", "ca-nô cao tốc"},
    {"sports car", "xe thể thao"},
    {"getaway car", "xe tẩu thoát"},
    {"armored car", "xe bọc thép"},
    {"armoured car", "xe bọc thép"},
    {"rocket launcher", "súng phóng tên lửa 3 đô ca"},
    {"flame thrower", "súng phun lửa"},
    {"machine gun", "súng máy"},
    {"sniper rifle", "súng bắn tỉa"},
    {"assault rifle", "súng trường tấn công"},
    {"brass knuckles", "tay đấm sắt"},
    {"baseball bat", "gậy bóng chày"},
    {"golf club", "gậy đánh golf"},
    {"body armor", "áo giáp chống đạn"},
    {"body armour", "áo giáp chống đạn"},
    {"wanted level", "mức truy nã"},
    {"wanted stars", "sao truy nã"},
    {"drug deal", "vụ giao dịch ma túy"},
    {"safe house", "nhà an toàn"},
    {"hotel room", "phòng khách sạn"},
    {"lawyer's office", "văn phòng luật sư"},
    {"clothes shop", "cửa hàng quần áo"},
    {"hardware store", "cửa hàng dụng cụ"},
    {"weapon shop", "cửa hàng vũ khí"},
    {"back alley", "con hẻm phía sau"},
    {"parking lot", "bãi đỗ xe"},
    {"construction site", "công trường xây dựng"},
    {"strip club", "câu lạc bộ đêm"},
    {"golf course", "sân golf"},
    {"air base", "căn cứ không quân"},
    {"shipping dock", "bến cảng"},
    {"come on", "thôi nào"},
    {"let's go", "đi thôi nào"},
    {"right now", "ngay bây giờ"},
    {"too late", "quá muộn rồi"},
    {"too far", "quá xa"},
    {"too fast", "quá nhanh"},
    {"too slow", "quá chậm"},
    {"no way", "không đời nào"},
    {"of course", "tất nhiên rồi"},
    {"over here", "ở đằng này"},
    {"over there", "ở đằng kia"},
    {"around here", "quanh đây"},
    {"each other", "lẫn nhau"},
    {"my friend", "bạn của tôi"},
    {"my money", "tiền của tôi"},
    {"the money", "số tiền đó"},
    {"the drugs", "lô hàng"},
    {"the cops", "cảnh sát"},
    {"the police", "cảnh sát"},
    {"the target", "mục tiêu"},
    {"the targets", "các mục tiêu"},
    {"the boss", "ông trùm"},
    {"the deal", "thương vụ"},
    {"the bomb", "quả bom"},
    {"the bombs", "các quả bom"},
    {"the van", "chiếc xe tải nhỏ"},
    {"the truck", "chiếc xe tải"},
    {"the boat", "chiếc thuyền"},
    {"the bike", "chiếc xe máy"},
    {"the car", "chiếc xe"},
    {"the vehicle", "chiếc xe"},
    {"the helicopter", "chiếc trực thăng"},
    {"the chopper", "chiếc trực thăng"},
    {"the plane", "chiếc máy bay"},
    {"the building", "tòa nhà"},
    {"the roof", "mái nhà"},
    {"the street", "đường phố"},
    {"the beach", "bãi biển"},
    {"the bridge", "cây cầu"},
    {"the airport", "sân bay"},
    {"the mall", "trung tâm thương mại"},
    {"the mansion", "dinh thự"},
    {"the estate", "dinh thự"},
    {"the yacht", "du thuyền"},
    {"the hotel", "khách sạn"},
    {"the club", "câu lạc bộ"},
    {"the bank", "ngân hàng"},
    {"the guard", "tên bảo vệ"},
    {"the guards", "đám bảo vệ"},
    {"the driver", "tài xế"},
    {"the gang", "băng đảng"},
    {"the cubans", "băng Cuba"},
    {"the haitians", "băng Haiti"},
    {"the bikers", "băng mô-tô"},
    {"the sharks", "băng Cá Mập"},
    {"the mafia", "băng Mafia"},
    {"pick up", "đón lấy"},
    {"drop off", "thả xuống"},
    {"blow up", "cho nổ tung"},
    {"take out", "hạ gục"},
    {"wipe out", "tiêu diệt sạch"},
    {"shut up", "im miệng đi"},
    {"wake up", "tỉnh dậy đi"},
    {"hurry up", "nhanh lên"},
    {"slow down", "giảm tốc độ"},
    {"speed up", "tăng tốc"},
    {"pull over", "tấp vào lề"},
    {"turn around", "quay đầu lại"},
    {"turn left", "rẽ trái"},
    {"turn right", "rẽ phải"},
    {"go back", "quay lại"},
    {"come back", "quay về"},
    {"get back", "quay lại"},
    {"stay here", "ở lại đây"},
    {"stay back", "lùi lại"},
    {"stay alive", "sống sót"},
    {"keep moving", "tiếp tục di chuyển"},
    {"hold on", "chờ chút"},
    {"hang on", "đợi chút"},
    {"good luck", "chúc may mắn"},
    {"thank you", "cảm ơn bạn"},
    {"excuse me", "xin lỗi"},
    {"i am", "tôi là"},
    {"you are", "bạn là"},
    {"he is", "hắn là"},
    {"she is", "cô ấy là"},
    {"we are", "chúng ta là"},
    {"they are", "chúng là"},
    {"there is", "có"},
    {"there are", "có những"},
    {"it is", "nó là"},
    {"has been", "đã bị"},
    {"have been", "đã được"},
    {"will be", "sẽ là"},
    {"going to", "sắp"},
    {"want to", "muốn"},
    {"need to", "cần phải"},
    {"have to", "phải"},
    {"got to", "phải"},
    {"try to", "cố gắng"},
    {"trying to", "đang cố"},
    {"able to", "có thể"},
    {"how to", "cách để"},
    {"used to", "từng"},
    {"do not", "đừng"},
    {"does not", "không"},
    {"did not", "đã không"},
    {"can not", "không thể"},
    {"will not", "sẽ không"},
    {"would not", "sẽ không"},
    {"could not", "không thể"},
    {"should not", "không nên"},
    {"is not", "không phải"},
    {"are not", "không phải"},
    {"was not", "đã không"},
    {"were not", "đã không"},
};

// --- Layer 3: Single-Word Comprehensive English -> Vietnamese Glossary ---
const PairEntry kWordGlossary[] = {
    // Contractions & pronouns
    {"i", "tôi"}, {"me", "tôi"}, {"my", "của tôi"}, {"mine", "của tôi"}, {"myself", "chính tôi"},
    {"you", "bạn"}, {"your", "của bạn"}, {"yours", "của bạn"}, {"yourself", "chính bạn"},
    {"he", "hắn"}, {"him", "hắn"}, {"his", "của hắn"}, {"himself", "chính hắn"},
    {"she", "cô ấy"}, {"her", "cô ấy"}, {"hers", "của cô ấy"}, {"herself", "chính cô ấy"},
    {"it", "nó"}, {"its", "của nó"}, {"itself", "chính nó"},
    {"we", "chúng ta"}, {"us", "chúng ta"}, {"our", "của chúng ta"}, {"ours", "của chúng ta"},
    {"they", "chúng"}, {"them", "chúng"}, {"their", "của chúng"}, {"themselves", "chính chúng"},
    {"i'm", "tôi đang"}, {"i've", "tôi đã"}, {"i'll", "tôi sẽ"}, {"i'd", "tôi sẽ"},
    {"you're", "bạn đang"}, {"you've", "bạn đã"}, {"you'll", "bạn sẽ"}, {"you'd", "bạn nên"},
    {"he's", "hắn đang"}, {"he'll", "hắn sẽ"}, {"she's", "cô ấy đang"}, {"she'll", "cô ấy sẽ"},
    {"it's", "đó là"}, {"it'll", "nó sẽ"}, {"we're", "chúng ta đang"}, {"we've", "chúng ta đã"},
    {"we'll", "chúng ta sẽ"}, {"they're", "chúng đang"}, {"they've", "chúng đã"}, {"they'll", "chúng sẽ"},
    {"don't", "đừng"}, {"doesn't", "không"}, {"didn't", "đã không"}, {"can't", "không thể"},
    {"cannot", "không thể"}, {"won't", "sẽ không"}, {"wouldn't", "sẽ không"}, {"couldn't", "không thể"},
    {"shouldn't", "không nên"}, {"isn't", "không phải"}, {"aren't", "không phải"},
    {"wasn't", "đã không"}, {"weren't", "đã không"}, {"haven't", "chưa"}, {"hasn't", "chưa"},
    {"hadn't", "chưa từng"}, {"let's", "hãy cùng"}, {"that's", "đó là"}, {"there's", "có"},
    {"what's", "cái gì"}, {"who's", "ai đang"}, {"where's", "ở đâu"}, {"here's", "đây là"},
    {"ain't", "không phải"}, {"gonna", "sắp"}, {"wanna", "muốn"}, {"gotta", "phải"},
    {"ya", "bạn"}, {"yeah", "ừ"}, {"yep", "đúng rồi"}, {"nope", "không đâu"},

    // Articles, prepositions, conjunctions, question words
    {"the", ""}, {"a", "một"}, {"an", "một"}, {"this", "này"}, {"that", "đó"},
    {"these", "những"}, {"those", "những"}, {"some", "một vài"}, {"any", "bất kỳ"},
    {"all", "tất cả"}, {"every", "mỗi"}, {"each", "mỗi"}, {"both", "cả hai"},
    {"no", "không"}, {"not", "không"}, {"never", "không bao giờ"}, {"always", "luôn luôn"},
    {"and", "và"}, {"or", "hoặc"}, {"but", "nhưng"}, {"so", "vì vậy"}, {"because", "bởi vì"},
    {"if", "nếu"}, {"unless", "trừ khi"}, {"while", "trong khi"}, {"when", "khi"},
    {"before", "trước khi"}, {"after", "sau khi"}, {"until", "cho đến khi"}, {"since", "từ khi"},
    {"than", "hơn"}, {"then", "sau đó"}, {"now", "bây giờ"}, {"here", "ở đây"}, {"there", "ở đó"},
    {"in", "trong"}, {"on", "trên"}, {"at", "tại"}, {"to", "đến"}, {"from", "từ"},
    {"into", "vào trong"}, {"onto", "lên trên"}, {"out", "ra ngoài"}, {"off", "khỏi"},
    {"up", "lên"}, {"down", "xuống"}, {"over", "qua"}, {"under", "dưới"}, {"near", "gần"},
    {"by", "bằng"}, {"with", "với"}, {"without", "không có"}, {"for", "cho"}, {"of", "của"},
    {"about", "về"}, {"around", "xung quanh"}, {"through", "xuyên qua"}, {"across", "băng qua"},
    {"behind", "phía sau"}, {"between", "giữa"}, {"against", "chống lại"}, {"towards", "hướng tới"},
    {"toward", "hướng tới"}, {"inside", "bên trong"}, {"outside", "bên ngoài"}, {"away", "đi xa"},
    {"back", "quay lại"}, {"again", "một lần nữa"}, {"still", "vẫn"}, {"just", "chỉ"},
    {"only", "chỉ"}, {"also", "cũng"}, {"too", "quá"}, {"very", "rất"}, {"really", "thực sự"},
    {"more", "thêm"}, {"most", "nhất"}, {"much", "nhiều"}, {"many", "nhiều"}, {"few", "ít"},
    {"enough", "đủ"}, {"well", "tốt"}, {"yes", "có"}, {"okay", "được rồi"}, {"ok", "được rồi"},
    {"please", "làm ơn"}, {"sorry", "xin lỗi"}, {"thanks", "cảm ơn"}, {"hello", "xin chào"},
    {"hey", "này"}, {"hi", "chào"}, {"bye", "tạm biệt"},
    {"what", "gì"}, {"who", "ai"}, {"where", "ở đâu"}, {"why", "tại sao"}, {"how", "làm thế nào"},
    {"which", "nào"}, {"whose", "của ai"},

    // Auxiliary & Core Verbs (+ common inflections)
    {"be", "là"}, {"am", "là"}, {"is", "là"}, {"are", "là"}, {"was", "đã là"}, {"were", "đã là"},
    {"been", "đã từng"}, {"being", "đang là"},
    {"have", "có"}, {"has", "có"}, {"had", "đã có"}, {"having", "đang có"},
    {"do", "làm"}, {"does", "làm"}, {"did", "đã làm"}, {"done", "xong"}, {"doing", "đang làm"},
    {"will", "sẽ"}, {"would", "sẽ"}, {"can", "có thể"}, {"could", "có thể"},
    {"shall", "sẽ"}, {"should", "nên"}, {"must", "phải"}, {"may", "có thể"}, {"might", "có thể"},
    {"go", "đi"}, {"goes", "đi"}, {"went", "đã đi"}, {"gone", "đã đi"}, {"going", "đang đi"},
    {"come", "đến"}, {"comes", "đến"}, {"came", "đã đến"}, {"coming", "đang đến"},
    {"get", "lấy"}, {"gets", "lấy"}, {"got", "đã có"}, {"gotten", "đã có"}, {"getting", "đang lấy"},
    {"take", "lấy"}, {"takes", "lấy"}, {"took", "đã lấy"}, {"taken", "bị lấy"}, {"taking", "đang lấy"},
    {"give", "đưa"}, {"gives", "đưa"}, {"gave", "đã đưa"}, {"given", "được trao"}, {"giving", "đang đưa"},
    {"make", "tạo"}, {"makes", "tạo"}, {"made", "đã tạo"}, {"making", "đang tạo"},
    {"see", "thấy"}, {"sees", "thấy"}, {"saw", "đã thấy"}, {"seen", "đã thấy"}, {"seeing", "đang thấy"},
    {"look", "nhìn"}, {"looks", "trông"}, {"looked", "đã nhìn"}, {"looking", "đang tìm"},
    {"watch", "theo dõi"}, {"watching", "đang theo dõi"},
    {"find", "tìm"}, {"finds", "tìm"}, {"found", "đã tìm thấy"}, {"finding", "đang tìm"},
    {"know", "biết"}, {"knows", "biết"}, {"knew", "đã biết"}, {"known", "được biết"},
    {"think", "nghĩ"}, {"thinks", "nghĩ"}, {"thought", "đã nghĩ"}, {"thinking", "đang nghĩ"},
    {"want", "muốn"}, {"wants", "muốn"}, {"wanted", "bị truy nã"},
    {"need", "cần"}, {"needs", "cần"}, {"needed", "cần thiết"},
    {"tell", "nói"}, {"tells", "nói"}, {"told", "đã nói"}, {"telling", "đang nói"},
    {"say", "nói"}, {"says", "nói"}, {"said", "đã nói"}, {"saying", "đang nói"},
    {"talk", "nói chuyện"}, {"talking", "đang nói chuyện"}, {"speak", "nói"},
    {"ask", "hỏi"}, {"asked", "đã hỏi"}, {"call", "gọi"}, {"called", "đã gọi"}, {"calling", "đang gọi"},
    {"use", "dùng"}, {"uses", "dùng"}, {"used", "đã dùng"}, {"using", "đang dùng"},
    {"work", "làm việc"}, {"working", "đang làm việc"}, {"worked", "đã làm việc"},
    {"try", "thử"}, {"tried", "đã thử"}, {"trying", "đang cố"},
    {"keep", "giữ"}, {"kept", "đã giữ"}, {"keeping", "đang giữ"},
    {"let", "để"}, {"leave", "rời khỏi"}, {"left", "bên trái"}, {"leaving", "đang rời đi"},
    {"put", "đặt"}, {"set", "đặt"}, {"place", "đặt"}, {"placed", "đã đặt"},
    {"bring", "mang"}, {"brought", "đã mang"}, {"send", "gửi"}, {"sent", "đã gửi"},
    {"show", "hiển thị"}, {"shown", "hiển thị"}, {"play", "chơi"}, {"playing", "đang chơi"},
    {"run", "chạy"}, {"running", "đang chạy"}, {"ran", "đã chạy"},
    {"walk", "đi bộ"}, {"walking", "đang đi bộ"}, {"move", "di chuyển"}, {"moving", "đang di chuyển"},
    {"stop", "dừng lại"}, {"stopped", "đã dừng"}, {"wait", "đợi"}, {"waiting", "đang đợi"},
    {"stay", "ở lại"}, {"stand", "đứng"}, {"sit", "ngồi"}, {"jump", "nhảy"}, {"climb", "trèo"},
    {"swim", "bơi"}, {"fall", "ngã"}, {"fell", "đã ngã"},
    {"drive", "lái xe"}, {"drives", "lái xe"}, {"drove", "đã lái"}, {"driving", "đang lái xe"},
    {"ride", "lái"}, {"riding", "đang lái"}, {"fly", "bay"}, {"flying", "đang bay"},
    {"park", "đỗ xe"}, {"parked", "đã đỗ"}, {"race", "đua"}, {"racing", "đang đua"},
    {"steer", "bẻ lái"}, {"accelerate", "tăng tốc"}, {"brake", "phanh"}, {"reverse", "lùi xe"},
    {"enter", "vào"}, {"exit", "thoát ra"}, {"open", "mở"}, {"close", "đóng"}, {"closed", "đã đóng"},
    {"lock", "khóa"}, {"locked", "bị khóa"}, {"unlock", "mở khóa"}, {"unlocked", "đã mở khóa"},
    {"start", "bắt đầu"}, {"started", "đã bắt đầu"}, {"finish", "hoàn thành"}, {"finished", "đã xong"},
    {"complete", "hoàn thành"}, {"completed", "đã hoàn thành"}, {"pass", "vượt qua"}, {"passed", "đã vượt qua"},
    {"fail", "thất bại"}, {"failed", "đã thất bại"}, {"win", "thắng"}, {"won", "đã thắng"},
    {"lose", "mất"}, {"lost", "đã mất"}, {"losing", "đang mất"},
    {"buy", "mua"}, {"bought", "đã mua"}, {"sell", "bán"}, {"sold", "đã bán"}, {"pay", "trả tiền"},
    {"paid", "đã trả"}, {"cost", "tốn"}, {"costs", "có giá"}, {"earn", "kiếm được"}, {"spend", "chi tiêu"},
    {"steal", "cướp"}, {"stole", "đã cướp"}, {"stolen", "bị đánh cắp"}, {"rob", "cướp"},
    {"kill", "tiêu diệt"}, {"kills", "hạ gục"}, {"killed", "đã bị hạ"}, {"killing", "đang tiêu diệt"},
    {"shoot", "bắn"}, {"shot", "đã bắn"}, {"shooting", "đang bắn"},
    {"fire", "bắn"}, {"firing", "đang bắn"}, {"aim", "ngắm"}, {"aiming", "đang ngắm"},
    {"hit", "đánh trúng"}, {"attack", "tấn công"}, {"fight", "chiến đấu"}, {"punch", "đấm"},
    {"kick", "đá"}, {"beat", "đánh bại"}, {"smash", "đập vỡ"}, {"crush", "nghiền nát"},
    {"destroy", "phá hủy"}, {"destroyed", "đã bị phá hủy"}, {"wreck", "phá nát"}, {"wrecked", "bị phá hỏng"},
    {"explode", "phát nổ"}, {"exploded", "đã phát nổ"}, {"burn", "đốt cháy"}, {"burned", "bị cháy"},
    {"damage", "gây sát thương"}, {"damaged", "bị hư hỏng"}, {"repair", "sửa chữa"}, {"fix", "sửa"},
    {"protect", "bảo vệ"}, {"defend", "phòng thủ"}, {"save", "cứu"}, {"rescue", "giải cứu"},
    {"help", "giúp"}, {"helped", "đã giúp"}, {"guard", "canh gác"}, {"cover", "yểm trợ"},
    {"follow", "bám theo"}, {"following", "đang bám theo"}, {"chase", "truy đuổi"}, {"catch", "bắt lấy"},
    {"escape", "trốn thoát"}, {"escaped", "đã trốn thoát"}, {"flee", "bỏ chạy"}, {"hide", "ẩn nấp"},
    {"meet", "gặp"}, {"met", "đã gặp"}, {"visit", "ghé thăm"}, {"return", "quay lại"},
    {"deliver", "giao"}, {"delivered", "đã giao"}, {"collect", "thu thập"}, {"collected", "đã thu thập"},
    {"grab", "chộp lấy"}, {"carry", "mang theo"}, {"drop", "thả"}, {"throw", "ném"}, {"plant", "đặt"},
    {"activate", "kích hoạt"}, {"activated", "đã kích hoạt"}, {"press", "nhấn"}, {"tap", "chạm"},
    {"hold", "giữ"}, {"release", "thả ra"}, {"swipe", "vuốt"}, {"touch", "chạm"}, {"select", "chọn"},
    {"change", "đổi"}, {"switch", "chuyển"}, {"reload", "nạp đạn"}, {"equip", "trang bị"},
    {"check", "kiểm tra"}, {"remember", "nhớ"}, {"forget", "quên"}, {"believe", "tin"},
    {"trust", "tin tưởng"}, {"hate", "ghét"}, {"love", "yêu"}, {"like", "thích"},
    {"hear", "nghe"}, {"heard", "đã nghe"}, {"listen", "lắng nghe"}, {"feel", "cảm thấy"},
    {"die", "chết"}, {"died", "đã chết"}, {"dead", "đã chết"}, {"alive", "còn sống"}, {"live", "sống"},
    {"hurt", "bị thương"}, {"injured", "bị thương"}, {"arrest", "bắt giữ"}, {"arrested", "bị bắt"},
    {"busted", "bị bắt"}, {"wasted", "bị hạ gục"}, {"warn", "cảnh báo"}, {"warning", "cảnh báo"},
    {"allow", "cho phép"}, {"allowed", "được phép"}, {"reach", "đến được"}, {"arrive", "tới nơi"},
    {"arrived", "đã tới"}, {"appear", "xuất hiện"}, {"disappear", "biến mất"},
    {"clear", "dọn sạch"}, {"clean", "làm sạch"}, {"break", "phá vỡ"}, {"broken", "bị hỏng"},
    {"turn", "rẽ"}, {"head", "tiến về"}, {"lead", "dẫn đường"}, {"push", "đẩy"}, {"pull", "kéo"},
    {"kick", "đá"}, {"ram", "húc"}, {"ramming", "đang húc"}, {"block", "chặn"}, {"blocked", "bị chặn"},
    {"cross", "vượt qua"}, {"enter", "bước vào"}, {"spawn", "xuất hiện"}, {"afford", "đủ tiền mua"},
    {"own", "sở hữu"}, {"owned", "đã sở hữu"}, {"control", "điều khiển"}, {"controls", "điều khiển"},

    // Common Nouns (GTA Vice City & Everyday)
    {"mission", "nhiệm vụ"}, {"missions", "các nhiệm vụ"}, {"job", "công việc"}, {"work", "công việc"},
    {"money", "tiền"}, {"cash", "tiền mặt"}, {"dollar", "đô-la"}, {"dollars", "đô-la"},
    {"price", "giá"}, {"bonus", "tiền thưởng"}, {"reward", "phần thưởng"}, {"profit", "lợi nhuận"},
    {"business", "công việc làm ăn"}, {"deal", "thương vụ"}, {"package", "gói hàng"}, {"packages", "các gói hàng"},
    {"goods", "hàng hóa"}, {"drugs", "ma túy"}, {"coke", "hàng trắng"}, {"product", "hàng hóa"},
    {"man", "gã"}, {"men", "những gã"}, {"guy", "gã"}, {"guys", "bọn chúng"},
    {"boy", "cậu nhóc"}, {"boys", "các anh em"}, {"girl", "cô gái"}, {"girls", "các cô gái"},
    {"woman", "người phụ nữ"}, {"women", "phụ nữ"}, {"person", "người"}, {"people", "mọi người"},
    {"friend", "người bạn"}, {"friends", "bạn bè"}, {"partner", "cộng sự"}, {"pal", "chiến hữu"},
    {"boss", "ông trùm"}, {"leader", "thủ lĩnh"}, {"chief", "sếp"}, {"colonel", "đại tá"},
    {"lawyer", "luật sư"}, {"contact", "đầu mối"}, {"client", "khách hàng"}, {"customer", "khách hàng"},
    {"driver", "tài xế"}, {"pilot", "phi công"}, {"guard", "bảo vệ"}, {"guards", "đám bảo vệ"},
    {"cop", "cảnh sát"}, {"cops", "cảnh sát"}, {"police", "cảnh sát"}, {"officer", "sĩ quan"},
    {"agent", "đặc vụ"}, {"agents", "đặc vụ"}, {"soldier", "binh lính"}, {"soldiers", "quân lính"},
    {"enemy", "kẻ địch"}, {"enemies", "kẻ địch"}, {"target", "mục tiêu"}, {"targets", "các mục tiêu"},
    {"gang", "băng đảng"}, {"gangs", "các băng đảng"}, {"member", "thành viên"}, {"members", "thành viên"},
    {"thug", "tên côn đồ"}, {"thugs", "đám côn đồ"}, {"killer", "sát thủ"}, {"assassin", "sát thủ"},
    {"traitor", "kẻ phản bội"}, {"snitch", "kẻ chỉ điểm"}, {"rat", "kẻ phản bội"}, {"fool", "đồ ngốc"},
    {"idiot", "đồ ngu"}, {"bastard", "tên khốn"}, {"jerk", "tên đểu"}, {"punk", "tên nhóc"},
    {"family", "gia đình"}, {"brother", "anh em"}, {"daughter", "con gái"}, {"son", "con trai"},
    {"car", "ô tô"}, {"cars", "xe cộ"}, {"vehicle", "phương tiện"}, {"vehicles", "các phương tiện"},
    {"truck", "xe tải"}, {"trucks", "xe tải"}, {"van", "xe tải nhỏ"}, {"bus", "xe buýt"},
    {"taxi", "xe taxi"}, {"cab", "xe taxi"}, {"limo", "xe limousine"}, {"ambulance", "xe cứu thương"},
    {"bike", "xe máy"}, {"bikes", "xe máy"}, {"motorcycle", "xe mô-tô"}, {"scooter", "xe tay ga"},
    {"boat", "thuyền"}, {"boats", "thuyền"}, {"yacht", "du thuyền"}, {"ship", "tàu"},
    {"helicopter", "trực thăng"}, {"chopper", "trực thăng"}, {"plane", "máy bay"}, {"jet", "máy bay phản lực"},
    {"tank", "xe tăng"}, {"wheel", "bánh xe"}, {"wheels", "bánh xe"}, {"tire", "lốp xe"}, {"tyre", "lốp xe"},
    {"engine", "động cơ"}, {"door", "cửa"}, {"doors", "cửa"}, {"window", "cửa sổ"}, {"windows", "cửa sổ"},
    {"roof", "mái nhà"}, {"seat", "ghế ngồi"}, {"trunk", "cốp xe"}, {"horn", "còi xe"}, {"siren", "còi hú"},
    {"weapon", "vũ khí"}, {"weapons", "vũ khí"}, {"gun", "khẩu súng"}, {"guns", "súng ống"},
    {"pistol", "súng lục"}, {"shotgun", "súng shotgun"}, {"rifle", "súng trường"}, {"sniper", "súng bắn tỉa"},
    {"uzi", "súng tiểu liên Uzi"}, {"minigun", "súng máy Minigun"}, {"rocket", "tên lửa"}, {"rockets", "tên lửa"},
    {"grenade", "lựu đạn"}, {"grenades", "lựu đạn"}, {"bomb", "quả bom"}, {"bombs", "bom"},
    {"knife", "con dao"}, {"sword", "thanh kiếm"}, {"katana", "kiếm Katana"}, {"chainsaw", "cưa máy"},
    {"ammo", "đạn"}, {"ammunition", "đạn dược"}, {"bullet", "viên đạn"}, {"bullets", "đạn"},
    {"clip", "băng đạn"}, {"explosion", "vụ nổ"}, {"fire", "lửa"}, {"smoke", "khói"},
    {"health", "máu"}, {"armor", "áo giáp"}, {"armour", "áo giáp"}, {"life", "mạng sống"},
    {"blood", "máu"}, {"body", "cơ thể"}, {"head", "đầu"}, {"face", "khuôn mặt"}, {"hand", "tay"},
    {"hands", "đôi tay"}, {"arm", "cánh tay"}, {"leg", "chân"}, {"eye", "mắt"}, {"eyes", "đôi mắt"},
    {"city", "thành phố"}, {"town", "thị trấn"}, {"island", "hòn đảo"}, {"beach", "bãi biển"},
    {"street", "đường phố"}, {"road", "con đường"}, {"alley", "con hẻm"}, {"bridge", "cây cầu"},
    {"bridges", "những cây cầu"}, {"highway", "đường cao tốc"}, {"corner", "góc phố"},
    {"building", "tòa nhà"}, {"house", "ngôi nhà"}, {"home", "nhà"}, {"hotel", "khách sạn"},
    {"room", "căn phòng"}, {"suite", "phòng VIP"}, {"office", "văn phòng"}, {"shop", "cửa hàng"},
    {"store", "cửa hàng"}, {"mall", "trung tâm thương mại"}, {"club", "câu lạc bộ"}, {"bar", "quán bar"},
    {"bank", "ngân hàng"}, {"hospital", "bệnh viện"}, {"airport", "sân bay"}, {"dock", "bến tàu"},
    {"docks", "bến cảng"}, {"port", "cảng"}, {"garage", "gara"}, {"warehouse", "nhà kho"},
    {"factory", "nhà máy"}, {"yard", "bãi"}, {"junkyard", "bãi phế liệu"}, {"mansion", "dinh thự"},
    {"estate", "dinh thự"}, {"property", "tài sản"}, {"asset", "tài sản"}, {"place", "nơi"},
    {"area", "khu vực"}, {"zone", "khu vực"}, {"location", "vị trí"}, {"point", "điểm"},
    {"spot", "địa điểm"}, {"site", "khu vực"}, {"base", "căn cứ"}, {"park", "công viên"},
    {"water", "nước"}, {"sea", "biển"}, {"ocean", "đại dương"}, {"sky", "bầu trời"}, {"ground", "mặt đất"},
    {"wall", "bức tường"}, {"gate", "cổng"}, {"stairs", "cầu thang"}, {"floor", "tầng"}, {"top", "đỉnh"},
    {"time", "thời gian"}, {"second", "giây"}, {"seconds", "giây"}, {"minute", "phút"}, {"minutes", "phút"},
    {"hour", "giờ"}, {"hours", "giờ"}, {"day", "ngày"}, {"days", "ngày"}, {"night", "đêm"},
    {"morning", "buổi sáng"}, {"tonight", "tối nay"}, {"tomorrow", "ngày mai"}, {"today", "hôm nay"},
    {"week", "tuần"}, {"year", "năm"}, {"years", "năm"},
    {"way", "đường"}, {"side", "phía"}, {"end", "cuối"}, {"start", "bắt đầu"}, {"line", "vạch"},
    {"marker", "điểm đánh dấu"}, {"blip", "chấm đánh dấu"}, {"radar", "bản đồ ra-đa"}, {"map", "bản đồ"},
    {"icon", "biểu tượng"}, {"button", "nút"}, {"screen", "màn hình"}, {"camera", "máy quay"},
    {"radio", "đài phát thanh"}, {"phone", "điện thoại"}, {"call", "cuộc gọi"}, {"message", "tin nhắn"},
    {"game", "trò chơi"}, {"level", "cấp độ"}, {"star", "sao"}, {"stars", "sao"}, {"score", "điểm số"},
    {"record", "kỷ lục"}, {"rank", "hạng"}, {"race", "cuộc đua"}, {"lap", "vòng đua"}, {"checkpoint", "điểm kiểm tra"},
    {"checkpoints", "các điểm kiểm tra"}, {"timer", "đồng hồ"}, {"speed", "tốc độ"}, {"distance", "khoảng cách"},
    {"meter", "thanh đo"}, {"bar", "thanh"}, {"limit", "giới hạn"}, {"danger", "nguy hiểm"},
    {"trouble", "rắc rối"}, {"problem", "vấn đề"}, {"mess", "mớ hỗn độn"}, {"plan", "kế hoạch"},
    {"chance", "cơ hội"}, {"luck", "may mắn"}, {"news", "tin tức"}, {"thing", "thứ"}, {"things", "mọi thứ"},
    {"stuff", "đồ đạc"}, {"shit", "thứ rác rưởi"}, {"hell", "địa ngục"}, {"fuck", "chết tiệt"},
    {"name", "tên"}, {"word", "lời"}, {"truth", "sự thật"}, {"lie", "lời nói dối"},
    {"clothes", "quần áo"}, {"outfit", "trang phục"}, {"suit", "bộ vest"}, {"uniform", "đồng phục"},
    {"key", "chìa khóa"}, {"card", "thẻ"}, {"ticket", "vé"}, {"photo", "bức ảnh"}, {"picture", "bức ảnh"},
    {"party", "bữa tiệc"}, {"music", "âm nhạc"}, {"band", "ban nhạc"}, {"concert", "buổi hòa nhạc"},
    {"pizza", "bánh pizza"}, {"food", "đồ ăn"}, {"drink", "đồ uống"}, {"weather", "thời tiết"},
    {"storm", "cơn bão"}, {"rain", "mưa"}, {"sun", "mặt trời"}, {"hurricane", "cơn bão lớn"},
    {"respect", "uy tín"}, {"power", "quyền lực"}, {"revenge", "trả thù"}, {"war", "cuộc chiến"},

    // Adjectives & Adverbs
    {"new", "mới"}, {"old", "cũ"}, {"big", "lớn"}, {"large", "lớn"}, {"huge", "khổng lồ"},
    {"small", "nhỏ"}, {"little", "nhỏ"}, {"short", "ngắn"}, {"long", "dài"}, {"high", "cao"},
    {"low", "thấp"}, {"fast", "nhanh"}, {"quick", "nhanh"}, {"quickly", "nhanh chóng"},
    {"slow", "chậm"}, {"slowly", "chậm rãi"}, {"hard", "khó"}, {"easy", "dễ"},
    {"good", "tốt"}, {"great", "tuyệt vời"}, {"best", "tốt nhất"}, {"better", "tốt hơn"},
    {"bad", "tệ"}, {"worst", "tệ nhất"}, {"worse", "tệ hơn"}, {"nice", "đẹp"}, {"fine", "ổn"},
    {"cool", "ngầu"}, {"crazy", "điên rồ"}, {"insane", "điên rồ"}, {"mad", "điên"}, {"angry", "tức giận"},
    {"happy", "vui vẻ"}, {"glad", "mừng"}, {"sorry", "tiếc"}, {"afraid", "sợ"}, {"scared", "sợ hãi"},
    {"safe", "an toàn"}, {"dangerous", "nguy hiểm"}, {"careful", "cẩn thận"}, {"ready", "sẵn sàng"},
    {"busy", "bận"}, {"free", "miễn phí"}, {"full", "đầy"}, {"empty", "trống"},
    {"heavy", "nặng"}, {"light", "nhẹ"}, {"hot", "nóng"}, {"cold", "lạnh"}, {"warm", "ấm"},
    {"clean", "sạch"}, {"dirty", "bẩn"}, {"dark", "tối"}, {"bright", "sáng"},
    {"right", "phải"}, {"wrong", "sai"}, {"true", "đúng"}, {"real", "thật"}, {"fake", "giả"},
    {"same", "giống nhau"}, {"different", "khác nhau"}, {"other", "khác"}, {"another", "khác"},
    {"next", "tiếp theo"}, {"last", "cuối cùng"}, {"first", "đầu tiên"}, {"second", "thứ hai"},
    {"third", "thứ ba"}, {"final", "cuối cùng"}, {"extra", "thêm"}, {"special", "đặc biệt"},
    {"secret", "bí mật"}, {"hidden", "bí mật"}, {"private", "riêng tư"}, {"public", "công cộng"},
    {"local", "địa phương"}, {"main", "chính"}, {"important", "quan trọng"}, {"serious", "nghiêm trọng"},
    {"severe", "nghiêm trọng"}, {"total", "tổng"}, {"complete", "hoàn toàn"}, {"entire", "toàn bộ"},
    {"whole", "toàn bộ"}, {"red", "đỏ"}, {"blue", "xanh dương"}, {"green", "xanh lá"},
    {"yellow", "vàng"}, {"pink", "hồng"}, {"white", "trắng"}, {"black", "đen"}, {"orange", "cam"},
    {"purple", "tím"}, {"gold", "vàng kim"}, {"silver", "bạc"},
    {"near", "gần"}, {"nearby", "gần đây"}, {"close", "gần"}, {"far", "xa"}, {"ahead", "phía trước"},
    {"forward", "phía trước"}, {"backward", "phía sau"}, {"left", "trái"}, {"north", "phía Bắc"},
    {"south", "phía Nam"}, {"east", "phía Đông"}, {"west", "phía Tây"},
    {"soon", "sớm"}, {"late", "muộn"}, {"early", "sớm"}, {"already", "đã"}, {"yet", "chưa"},
    {"together", "cùng nhau"}, {"alone", "một mình"}, {"almost", "gần như"}, {"maybe", "có lẽ"},
    {"perhaps", "có lẽ"}, {"probably", "có thể"}, {"definitely", "chắc chắn"}, {"sure", "chắc chắn"},
    {"actually", "thực ra"}, {"finally", "cuối cùng"}, {"suddenly", "bất ngờ"},
    {"one", "một"}, {"two", "hai"}, {"three", "ba"}, {"four", "bốn"}, {"five", "năm"},
    {"six", "sáu"}, {"seven", "bảy"}, {"eight", "tám"}, {"nine", "chín"}, {"ten", "mười"},
    {"hundred", "trăm"}, {"thousand", "nghìn"}, {"million", "triệu"},
    {"nothing", "không có gì"}, {"something", "thứ gì đó"}, {"anything", "bất cứ thứ gì"},
    {"everything", "mọi thứ"}, {"someone", "ai đó"}, {"anyone", "bất kỳ ai"},
    {"everyone", "mọi người"}, {"nobody", "không ai"}, {"noone", "không ai"},
    {"somewhere", "đâu đó"}, {"anywhere", "bất cứ đâu"}, {"everywhere", "khắp nơi"},
};

const std::unordered_map<std::string, std::string>& getExactMap() {
    static std::unordered_map<std::string, std::string> map = []() {
        std::unordered_map<std::string, std::string> m;
        m.reserve(256);
        for (const auto& e : kExactLines) {
            m[normalizeLookupKey(e.en)] = e.vi;
        }
        return m;
    }();
    return map;
}

const std::unordered_map<std::string, std::string>& getWordMap() {
    static std::unordered_map<std::string, std::string> map = []() {
        std::unordered_map<std::string, std::string> m;
        m.reserve(1024);
        for (const auto& e : kWordGlossary) {
            m[e.en] = e.vi;
        }
        return m;
    }();
    return map;
}

struct Token {
    std::string raw;
    std::string lower;
    bool isWord = false;
};

std::vector<Token> tokenize(const std::string& text) {
    std::vector<Token> tokens;
    size_t i = 0;
    while (i < text.size()) {
        if (isWordChar(static_cast<unsigned char>(text[i]))) {
            size_t start = i;
            while (i < text.size() && isWordChar(static_cast<unsigned char>(text[i]))) {
                ++i;
            }
            // Keep trailing possessive 's attached cleanly
            std::string w = text.substr(start, i - start);
            tokens.push_back({w, toLowerAscii(w), true});
        } else {
            size_t start = i;
            while (i < text.size() && !isWordChar(static_cast<unsigned char>(text[i]))) {
                ++i;
            }
            std::string sep = text.substr(start, i - start);
            tokens.push_back({sep, sep, false});
        }
    }
    return tokens;
}

// Look up a single English word with basic morphological stemming fallback (-s, -es, -ed, -ing, 's)
bool lookupWordWithStemming(const std::string& lower, std::string& outVi) {
    const auto& dict = getWordMap();
    auto it = dict.find(lower);
    if (it != dict.end()) {
        outVi = it->second;
        return true;
    }

    // Possessive "'s" (e.g., "Ken's", "Colonel's")
    if (lower.size() > 2 && lower.compare(lower.size() - 2, 2, "'s") == 0) {
        std::string base = lower.substr(0, lower.size() - 2);
        auto itBase = dict.find(base);
        if (itBase != dict.end() && !itBase->second.empty()) {
            outVi = "của " + itBase->second;
            return true;
        }
    }

    // Regular -ing (e.g., "driving" -> "drive", "shooting" -> "shoot")
    if (lower.size() > 4 && lower.compare(lower.size() - 3, 3, "ing") == 0) {
        std::string stem = lower.substr(0, lower.size() - 3);
        auto it1 = dict.find(stem);
        if (it1 != dict.end() && !it1->second.empty()) {
            outVi = "đang " + it1->second;
            return true;
        }
        auto it2 = dict.find(stem + "e");
        if (it2 != dict.end() && !it2->second.empty()) {
            outVi = "đang " + it2->second;
            return true;
        }
        if (stem.size() >= 2 && stem[stem.size() - 1] == stem[stem.size() - 2]) {
            auto it3 = dict.find(stem.substr(0, stem.size() - 1));
            if (it3 != dict.end() && !it3->second.empty()) {
                outVi = "đang " + it3->second;
                return true;
            }
        }
    }

    // Regular -ed
    if (lower.size() > 3 && lower.compare(lower.size() - 2, 2, "ed") == 0) {
        std::string stem = lower.substr(0, lower.size() - 2);
        auto it1 = dict.find(stem);
        if (it1 != dict.end() && !it1->second.empty()) {
            outVi = "đã " + it1->second;
            return true;
        }
        auto it2 = dict.find(stem + "e");
        if (it2 != dict.end() && !it2->second.empty()) {
            outVi = "đã " + it2->second;
            return true;
        }
    }

    // Regular -es / -s plural or 3rd-person singular
    if (lower.size() > 3 && lower.compare(lower.size() - 2, 2, "es") == 0) {
        auto it1 = dict.find(lower.substr(0, lower.size() - 2));
        if (it1 != dict.end() && !it1->second.empty()) {
            outVi = it1->second;
            return true;
        }
    }
    if (lower.size() > 2 && lower.back() == 's' && lower[lower.size() - 2] != 's') {
        auto it1 = dict.find(lower.substr(0, lower.size() - 1));
        if (it1 != dict.end() && !it1->second.empty()) {
            outVi = it1->second;
            return true;
        }
    }

    return false;
}

// Multi-word phrase + word-level translation for a single clause/fragment
std::string translateFragment(const std::string& fragment) {
    std::string trimmed = trimWhitespace(fragment);
    if (trimmed.empty()) return {};

    // Check exact dictionary for this fragment first
    const auto& exact = getExactMap();
    auto exactIt = exact.find(normalizeLookupKey(trimmed));
    if (exactIt != exact.end()) {
        return exactIt->second;
    }

    // Build phrase index (sorted by word-sequence match via lowercase map)
    static const std::unordered_map<std::string, std::string> phraseMap = []() {
        std::unordered_map<std::string, std::string> m;
        m.reserve(512);
        for (const auto& p : kMultiWordPhrases) {
            m[toLowerAscii(p.en)] = p.vi;
        }
        return m;
    }();

    std::vector<Token> tokens = tokenize(trimmed);
    // Collect indices of word tokens for n-gram phrase lookup (up to 5 words)
    std::vector<size_t> wordIndices;
    wordIndices.reserve(tokens.size());
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].isWord) wordIndices.push_back(i);
    }

    std::string result;
    result.reserve(trimmed.size() * 2);

    size_t tokPos = 0;
    size_t wordPos = 0;
    while (tokPos < tokens.size()) {
        if (!tokens[tokPos].isWord) {
            // Preserve punctuation cleanly, collapsing excessive spaces
            const std::string& sep = tokens[tokPos].raw;
            for (char c : sep) {
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                    if (!result.empty() && result.back() != ' ') {
                        result.push_back(' ');
                    }
                } else {
                    // Remove space before punctuation like '.', ',', '!', '?'
                    if ((c == '.' || c == ',' || c == '!' || c == '?' || c == ':' || c == ';') &&
                        !result.empty() && result.back() == ' ') {
                        result.pop_back();
                    }
                    result.push_back(c);
                }
            }
            ++tokPos;
            continue;
        }

        // Try longest multi-word phrase match (5 words down to 2 words)
        bool matchedPhrase = false;
        size_t maxLen = std::min<size_t>(5, wordIndices.size() - wordPos);
        for (size_t n = maxLen; n >= 2; --n) {
            // Ensure separators between these n words are pure spaces/hyphens (no sentence punctuation)
            bool cleanSpan = true;
            std::string candidate;
            for (size_t k = 0; k < n; ++k) {
                if (k > 0) {
                    size_t prevTok = wordIndices[wordPos + k - 1];
                    size_t nextTok = wordIndices[wordPos + k];
                    for (size_t s = prevTok + 1; s < nextTok; ++s) {
                        for (char c : tokens[s].raw) {
                            if (c != ' ' && c != '-' && c != '\t') {
                                cleanSpan = false;
                                break;
                            }
                        }
                        if (!cleanSpan) break;
                    }
                    if (!cleanSpan) break;
                    candidate.push_back(' ');
                }
                candidate += tokens[wordIndices[wordPos + k]].lower;
            }
            if (!cleanSpan) continue;

            auto pit = phraseMap.find(candidate);
            if (pit != phraseMap.end()) {
                if (!pit->second.empty()) {
                    if (!result.empty() && result.back() != ' ' && result.back() != '(' && result.back() != '"') {
                        result.push_back(' ');
                    }
                    result += pit->second;
                }
                tokPos = wordIndices[wordPos + n - 1] + 1;
                wordPos += n;
                matchedPhrase = true;
                break;
            }
        }
        if (matchedPhrase) continue;

        // Single-word lookup (with stemming)
        const Token& t = tokens[tokPos];
        std::string vi;
        if (lookupWordWithStemming(t.lower, vi)) {
            if (!vi.empty()) {
                if (!result.empty() && result.back() != ' ' && result.back() != '(' &&
                    result.back() != '"' && result.back() != '-') {
                    result.push_back(' ');
                }
                result += vi;
            }
        } else {
            // Preserve proper nouns, numbers, currency ($5000), vehicle names, etc.
            if (!result.empty() && result.back() != ' ' && result.back() != '(' &&
                result.back() != '"' && result.back() != '-' && result.back() != '$') {
                result.push_back(' ');
            }
            result += t.raw;
        }
        ++tokPos;
        ++wordPos;
    }

    return collapseSpaces(result);
}

// --- Layer 2b: Structural GTA Mission Sentence Pattern Translator ---
struct PrefixPattern {
    const char* enPrefix;
    const char* viPrefix;
};

const PrefixPattern kDirectivePatterns[] = {
    {"go back to ", "Hãy quay lại "},
    {"drive back to ", "Hãy lái xe quay lại "},
    {"get back into ", "Hãy quay lại "},
    {"get back in ", "Hãy quay lại "},
    {"get back on ", "Hãy quay lại lên "},
    {"get out of ", "Hãy ra khỏi "},
    {"get into ", "Hãy lên "},
    {"get in ", "Hãy lên "},
    {"get on ", "Hãy lên "},
    {"go to ", "Hãy đi đến "},
    {"head to ", "Hãy tiến về "},
    {"drive to ", "Hãy lái xe đến "},
    {"fly to ", "Hãy bay đến "},
    {"sail to ", "Hãy lái thuyền đến "},
    {"return to ", "Hãy quay về "},
    {"walk into ", "Hãy đi vào "},
    {"drive into ", "Hãy lái xe vào "},
    {"park in ", "Hãy đỗ xe tại "},
    {"follow ", "Hãy bám theo "},
    {"chase ", "Hãy truy đuổi "},
    {"protect ", "Hãy bảo vệ "},
    {"defend ", "Hãy phòng thủ "},
    {"kill ", "Hãy tiêu diệt "},
    {"take out ", "Hãy hạ gục "},
    {"eliminate ", "Hãy tiêu diệt "},
    {"wipe out ", "Hãy tiêu diệt sạch "},
    {"destroy ", "Hãy phá hủy "},
    {"blow up ", "Hãy cho nổ tung "},
    {"steal ", "Hãy cướp "},
    {"find ", "Hãy tìm "},
    {"locate ", "Hãy xác định vị trí "},
    {"collect ", "Hãy thu thập "},
    {"pick up ", "Hãy đón "},
    {"deliver ", "Hãy giao "},
    {"meet ", "Hãy gặp "},
    {"wait for ", "Hãy đợi "},
    {"rescue ", "Hãy giải cứu "},
    {"save ", "Hãy cứu "},
    {"stop ", "Hãy ngăn chặn "},
    {"don't let ", "Đừng để "},
    {"do not let ", "Đừng để "},
    {"make sure ", "Hãy đảm bảo "},
    {"press ", "Nhấn "},
    {"tap ", "Chạm "},
    {"hold ", "Giữ "},
    {"use ", "Sử dụng "},
    {"swipe ", "Vuốt "},
};

bool splitTwoSlotPattern(
    const std::string& lower,
    const std::string& orig,
    const char* prefix,
    const char* middle,
    std::string& outA,
    std::string& outB) {
    size_t plen = std::strlen(prefix);
    size_t mlen = std::strlen(middle);
    if (lower.size() <= plen + mlen) return false;
    if (lower.compare(0, plen, prefix) != 0) return false;
    size_t midPos = lower.find(middle, plen);
    if (midPos == std::string::npos) return false;
    outA = orig.substr(plen, midPos - plen);
    outB = orig.substr(midPos + mlen);
    return !trimWhitespace(outA).empty() && !trimWhitespace(outB).empty();
}

std::string translateSingleSentence(const std::string& sentence) {
    std::string trimmed = trimWhitespace(sentence);
    if (trimmed.empty()) return {};

    // Extract trailing punctuation (. ! ?)
    std::string trailingPunct;
    while (!trimmed.empty() &&
           (trimmed.back() == '.' || trimmed.back() == '!' || trimmed.back() == '?')) {
        trailingPunct.insert(trailingPunct.begin(), trimmed.back());
        trimmed.pop_back();
    }
    trimmed = trimWhitespace(trimmed);
    if (trimmed.empty()) return trailingPunct;

    // 1. Exact lookup on sentence
    const auto& exact = getExactMap();
    auto exactIt = exact.find(normalizeLookupKey(trimmed));
    if (exactIt != exact.end()) {
        std::string res = exactIt->second;
        if (!trailingPunct.empty() && !res.empty() &&
            res.back() != '!' && res.back() != '?' && res.back() != '.') {
            res += trailingPunct;
        }
        return res;
    }

    std::string lower = toLowerAscii(trimmed);
    std::string slotA, slotB;

    // 2. Two-slot GTA structural patterns ("Take X to Y", "Press X to Y", "Meet X at Y", ...)
    if (splitTwoSlotPattern(lower, trimmed, "take ", " back to ", slotA, slotB) ||
        splitTwoSlotPattern(lower, trimmed, "bring ", " back to ", slotA, slotB)) {
        std::string res = "Hãy đưa " + translateFragment(slotA) + " quay về " + translateFragment(slotB);
        return collapseSpaces(res) + trailingPunct;
    }
    if (splitTwoSlotPattern(lower, trimmed, "take ", " to ", slotA, slotB) ||
        splitTwoSlotPattern(lower, trimmed, "bring ", " to ", slotA, slotB)) {
        std::string res = "Hãy đưa " + translateFragment(slotA) + " đến " + translateFragment(slotB);
        return collapseSpaces(res) + trailingPunct;
    }
    if (splitTwoSlotPattern(lower, trimmed, "deliver ", " to ", slotA, slotB)) {
        std::string res = "Hãy giao " + translateFragment(slotA) + " đến " + translateFragment(slotB);
        return collapseSpaces(res) + trailingPunct;
    }
    if (splitTwoSlotPattern(lower, trimmed, "meet ", " at ", slotA, slotB)) {
        std::string res = "Hãy gặp " + translateFragment(slotA) + " tại " + translateFragment(slotB);
        return collapseSpaces(res) + trailingPunct;
    }
    if (splitTwoSlotPattern(lower, trimmed, "press ", " to ", slotA, slotB)) {
        std::string res = "Nhấn " + translateFragment(slotA) + " để " + translateFragment(slotB);
        return collapseSpaces(res) + trailingPunct;
    }
    if (splitTwoSlotPattern(lower, trimmed, "tap ", " to ", slotA, slotB)) {
        std::string res = "Chạm " + translateFragment(slotA) + " để " + translateFragment(slotB);
        return collapseSpaces(res) + trailingPunct;
    }
    if (splitTwoSlotPattern(lower, trimmed, "hold ", " to ", slotA, slotB)) {
        std::string res = "Giữ " + translateFragment(slotA) + " để " + translateFragment(slotB);
        return collapseSpaces(res) + trailingPunct;
    }
    if (splitTwoSlotPattern(lower, trimmed, "use ", " to ", slotA, slotB)) {
        std::string res = "Dùng " + translateFragment(slotA) + " để " + translateFragment(slotB);
        return collapseSpaces(res) + trailingPunct;
    }

    // 3. Single-slot imperative directive patterns
    for (const auto& pat : kDirectivePatterns) {
        size_t plen = std::strlen(pat.enPrefix);
        if (lower.size() > plen && lower.compare(0, plen, pat.enPrefix) == 0) {
            std::string rest = trimmed.substr(plen);
            std::string res = std::string(pat.viPrefix) + translateFragment(rest);
            return collapseSpaces(res) + trailingPunct;
        }
    }

    // 4. General phrase + word-level translation
    std::string translated = translateFragment(trimmed);
    capitalizeFirstLetter(translated);
    return translated + trailingPunct;
}

} // namespace

std::string mapGtaKeyTokenToVi(const std::string& tag) {
    if (tag == "PED_FIREWEAPON" || tag == "VEHICLE_FIREWEAPON") return "nút bắn";
    if (tag == "PED_LOCK_TARGET") return "nút ngắm";
    if (tag == "PED_SPRINT") return "nút chạy nhanh";
    if (tag == "PED_JUMPING") return "nút nhảy";
    if (tag == "PED_DUCK") return "nút ngồi xuống";
    if (tag == "VEHICLE_ENTER_EXIT") return "nút lên/xuống xe";
    if (tag == "VEHICLE_ACCELERATE") return "nút ga";
    if (tag == "VEHICLE_BRAKE") return "nút phanh";
    if (tag == "VEHICLE_HANDBRAKE") return "nút phanh tay";
    if (tag == "VEHICLE_HORN") return "nút còi xe";
    if (tag == "TOGGLE_SUBMISSIONS") return "nút nhiệm vụ phụ";
    if (tag == "CAMERA_CHANGE_VIEW_ALL_SITUATIONS") return "nút đổi góc camera";
    if (tag == "PED_CYCLE_WEAPON_LEFT" || tag == "PED_CYCLE_WEAPON_RIGHT") return "nút đổi vũ khí";
    if (tag == "PED_LOOKBEHIND" || tag == "VEHICLE_LOOKBEHIND") return "nút nhìn phía sau";
    if (tag == "VEHICLE_LOOKLEFT" || tag == "VEHICLE_LOOKRIGHT") return "nút nhìn hai bên";
    return "nút điều khiển";
}

std::string CleanGtaControlTags(const std::string& raw) {
    std::string clean;
    clean.reserve(raw.size());

    for (size_t i = 0; i < raw.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == '~') {
            size_t end = raw.find('~', i + 1);
            if (end != std::string::npos && end - i <= 40) {
                std::string tag = raw.substr(i + 1, end - i - 1);
                if (tag == "n" || tag == "N") {
                    clean.push_back(' ');
                } else if (tag == "k" || tag == "K") {
                    // GTA control key sequence: ~k~~KEY_NAME~
                    if (end + 1 < raw.size() && raw[end + 1] == '~') {
                        size_t keyEnd = raw.find('~', end + 2);
                        if (keyEnd != std::string::npos && keyEnd - end <= 48) {
                            std::string keyTag = raw.substr(end + 2, keyEnd - (end + 2));
                            if (!clean.empty() && clean.back() != ' ') clean.push_back(' ');
                            clean += mapGtaKeyTokenToVi(keyTag);
                            clean.push_back(' ');
                            i = keyEnd;
                            continue;
                        }
                    }
                }
                i = end;
                continue;
            }
            // Stray unpaired '~' -> drop it cleanly
            continue;
        }
        if (c < 0x20 && c != '\n' && c != '\t') {
            continue;
        }
        clean.push_back(raw[i]);
    }

    return collapseSpaces(clean);
}

std::string TranslateGtavcToVietnamese(const std::string& rawInput) {
    bool inputAlreadyVi = containsVietnameseUtf8(rawInput);
    std::string cleaned = CleanGtaControlTags(rawInput);
    if (cleaned.empty()) return {};

    // Already Vietnamese (e.g. our own Mod status messages) -> pass through untouched
    if (inputAlreadyVi) {
        return cleaned;
    }

    // 1. Full-string exact match first
    const auto& exact = getExactMap();
    auto fullIt = exact.find(normalizeLookupKey(cleaned));
    if (fullIt != exact.end()) {
        return fullIt->second;
    }

    // 2. Split into sentences on '.', '!', '?' (preserving acronyms/decimals like "1.5" or "Mr.")
    std::vector<std::string> sentences;
    size_t start = 0;
    for (size_t i = 0; i < cleaned.size(); ++i) {
        char c = cleaned[i];
        if (c == '.' || c == '!' || c == '?') {
            // Skip decimal numbers like "$5.00" or "2.5"
            if (c == '.' && i > 0 && i + 1 < cleaned.size() &&
                std::isdigit(static_cast<unsigned char>(cleaned[i - 1])) &&
                std::isdigit(static_cast<unsigned char>(cleaned[i + 1]))) {
                continue;
            }
            // Consume consecutive punctuation like "!!" or "..."
            while (i + 1 < cleaned.size() &&
                   (cleaned[i + 1] == '.' || cleaned[i + 1] == '!' || cleaned[i + 1] == '?')) {
                ++i;
            }
            sentences.push_back(cleaned.substr(start, i - start + 1));
            start = i + 1;
        }
    }
    if (start < cleaned.size()) {
        sentences.push_back(cleaned.substr(start));
    }

    std::string out;
    out.reserve(cleaned.size() * 2);
    for (const auto& sent : sentences) {
        std::string t = translateSingleSentence(sent);
        if (t.empty()) continue;
        if (!out.empty()) out.push_back(' ');
        out += t;
    }

    out = collapseSpaces(out);
    capitalizeFirstLetter(out);
    return out;
}

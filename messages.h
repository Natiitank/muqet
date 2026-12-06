// messages.h
// Nurse-friendly messages in English and Amharic (አማርኛ).
//
// A beep only says "something is wrong". In a busy ward, one nurse may watch many
// babies, so each alarm says WHAT happened and WHAT TO DO, in the language the
// nurse thinks in. Works fully offline: no internet needed.
//
// NOTE: please have a native speaker proofread the Amharic before the demo.

#pragma once
#include "safety.h"

enum class Notice : int {
    MainsLost = 100,
    MainsRestored,
    KangarooCare,
    EarlyWarningCold
};

struct NurseMessage {
    const char* en;
    const char* am;
};

inline NurseMessage message_for(Alarm a) {
    switch (a) {
        case Alarm::None:
            return {"All normal. Baby is warm.",
                    "ሁሉም ነገር ደህና ነው። ሕፃኑ በቂ ሙቀት አለው።"};
        case Alarm::WarmingUp:
            return {"Warming up the incubator.",
                    "ማቀፊያው እየሞቀ ነው።"};
        case Alarm::HighTemp:
            return {"Temperature is high. Heater is being reduced.",
                    "የሙቀት መጠኑ ከፍ ብሏል። ማሞቂያው እየቀነሰ ነው።"};
        case Alarm::LowTemp:
            return {"Temperature is low. Please check the baby.",
                    "የሙቀት መጠኑ ዝቅ ብሏል። እባክዎ ሕፃኑን ይፈትሹ።"};
        case Alarm::ProbeDetached:
            return {"Skin sensor came off the baby. Please re-attach it. Using air temperature for now.",
                    "የቆዳ ሙቀት መለኪያው ከሕፃኑ ተላቅቋል። እባክዎ መልሰው ይለጥፉት። ለጊዜው የአየር ሙቀት ጥቅም ላይ እየዋለ ነው።"};
        case Alarm::ControllerFault:
            return {"Controller software stopped. Heater switched off for safety. Restarting automatically.",
                    "የሙቀት መቆጣጠሪያው ሶፍትዌር ቆሟል። ለደህንነት ሲባል ማሞቂያው ጠፍቷል። በራሱ እንደገና እየጀመረ ነው።"};
        case Alarm::ControllerRecovered:
            return {"Controller restarted and checked. Heater is back on.",
                    "መቆጣጠሪያው እንደገና ተጀምሮ ተፈትሿል። ማሞቂያው ተመልሶ በርቷል።"};
        case Alarm::OverTempTrip:
            return {"DANGER: too hot. Heater cut off. Call a nurse and check the baby now.",
                    "አደጋ፦ ሙቀቱ በጣም ከፍ ብሏል። ማሞቂያው ተቆርጧል። ነርስ ይጥሩ፤ ሕፃኑን አሁኑኑ ይፈትሹ።"};
        case Alarm::SensorFault:
            return {"Temperature sensor not responding. Heater switched off for safety. Check the sensor cable.",
                    "የሙቀት መለኪያው ምላሽ አይሰጥም። ለደህንነት ሲባል ማሞቂያው ጠፍቷል። የመለኪያውን ገመድ ይፈትሹ።"};
    }
    return {"", ""};
}

inline NurseMessage message_for(Notice n) {
    switch (n) {
        case Notice::MainsLost:
            return {"Power cut. Running on battery in energy-saving mode.",
                    "የኤሌክትሪክ ኃይል ተቋርጧል። ኃይል ቆጣቢ በሆነ ሁኔታ በባትሪ እየሰራ ነው።"};
        case Notice::MainsRestored:
            return {"Power is back. Normal heating restored.",
                    "የኤሌክትሪክ ኃይል ተመልሷል። መደበኛ ማሞቅ ቀጥሏል።"};
        case Notice::KangarooCare:
            return {"Battery running low. Start kangaroo care now: place the baby skin-to-skin on the mother's chest.",
                    "ባትሪው እያለቀ ነው። የካንጋሮ እንክብካቤ አሁን ይጀምሩ፦ ሕፃኑን ከእናቱ ደረት ላይ ቆዳ ለቆዳ ያድርጉት።"};
        case Notice::EarlyWarningCold:
            return {"Early warning: temperature is falling and will become unsafe soon. Close the port / check the baby.",
                    "ቅድመ ማስጠንቀቂያ፦ ሙቀቱ እየቀነሰ ነው፤ በቅርቡ አደገኛ ሊሆን ይችላል። በሩን ይዝጉ / ሕፃኑን ይፈትሹ።"};
    }
    return {"", ""};
}

// Само за тестова компилация (-DDEMO): измислени състояния за преглед на интерфейса.
static dev::Snapshot demoState() {
    dev::Snapshot s;
    wchar_t v[8] = L"";
    GetEnvironmentVariableW(L"PS3_DEMO", v, 8);
    int n = _wtoi(v);
    s.radio = true; s.radioAddress = 0x001A7DDA7113ull;
    if (n == 0) { s.rawUsb = true; return s; }
    s.bthps3 = s.dshidmini = true;
    dev::Controller c;
    c.address = L"04:76:6E:12:34:56"; c.slot = 1; c.battery = 0xEE;
    c.instanceId = L"USB\\DEMO"; c.hasHost = true; c.host = n == 1 ? 0x112233445566ull : s.radioAddress;
    if (n == 3) { c.wireless = true; c.battery = 4; c.instanceId = L"BTHPS3BUS\\DEMO"; }
    if (GetEnvironmentVariableW(L"PS3_BAT", v, 8)) c.battery = (BYTE)_wtoi(v);
    s.vigem = true; s.psMode = GetEnvironmentVariableW(L"PS3_STYLE", v, 8) > 0;
    c.mode = s.psMode ? 4 : 5;
    s.controllers.push_back(c);
    return s;
}

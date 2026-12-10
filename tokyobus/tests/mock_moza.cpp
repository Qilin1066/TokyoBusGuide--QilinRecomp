// A stand-in for MOZA_SDK.dll in wheel_test (after APB Arcade's): only the pointer/int Win64 functions MozaAngle
// calls, under MOZA's exported names (mock_moza.def). No vendor code, no hardware.
namespace {
float angle = 0;
int error = 0, installs = 0, removes = 0;
}  // namespace
extern "C" {
void mock_install() { ++installs; }
void mock_remove() { ++removes; }
const void* mock_read(int& result) {
    result = error;
    return error && error != 5 ? nullptr : &angle;
}
void mock_set_angle(float value) { angle = value; }
void mock_set_error(int value) { error = value; }
int mock_installs() { return installs; }
int mock_removes() { return removes; }
}

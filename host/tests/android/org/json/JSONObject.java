// A stand-in for DeviceBuildTest (tools/player-kit/android/check-java.sh).
package org.json;

// (The programs' stand-in answers nothing to read.)
public class JSONObject {
    public JSONObject(String text) throws JSONException {}
    public String optString(String name, String otherwise) { return otherwise; }
}

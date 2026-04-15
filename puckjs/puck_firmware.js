/* ============================================================================
 *  Puck.js  -  Click-broadcaster for the MKR1010 gateway  (safe v2)
 * ----------------------------------------------------------------------------
 *  Detects single / double / triple clicks and broadcasts them as BLE
 *  manufacturer-data so the MKR WiFi 1010 gateway can forward to ThingsBoard.
 *
 *  This version is written defensively so it won't cause the Puck's bootloader
 *  to flash the red "error" LED on older Espruino builds:
 *    - All setup runs inside E.on('init', ...), not at top level.
 *    - NRF.setAdvertising uses only the minimal, widely-supported options.
 *    - Advertising is wrapped in try/catch so a single bad option won't
 *      leave an uncaught exception.
 *
 *  HOW TO FLASH
 *  ------------
 *   1. Open the Espruino Web IDE (https://www.espruino.com/ide/).
 *   2. Connect to the Puck over Web Bluetooth.
 *   3. Edit PUCK_ID below so each puck has a unique number (1..255).
 *   4. Click "Send to Espruino" (uploads to RAM).
 *   5. At the > prompt type: save()    (persists across power-down)
 *
 *  If you already saved the buggy version and the Puck boots into red blink,
 *  recover with: reset(true)   then re-upload this file and save() again.
 * ============================================================================
 */

// ---- CONFIG ----------------------------------------------------------------

// Give each Puck a unique id in 1..255.
var PUCK_ID = 1;

// Gap (ms) after the last press before we commit the click count.
var CLICK_WINDOW_MS = 350;

// BLE advertising interval (ms). Espruino clamps to a valid range internally.
var ADV_INTERVAL_MS = 100;

// Manufacturer ID (must match the gateway). 0xFFFF is reserved for testing.
var MFR_ID = 0xFFFF;
var MAGIC  = 0xBE;

// ---- STATE -----------------------------------------------------------------

var clickCount = 0;
var clickTimer = null;
var sequence   = 0;

// ---- HELPERS ---------------------------------------------------------------

function flash(pin, ms) {
    pin.write(true);
    setTimeout(function () { pin.write(false); }, ms || 80);
}

// Push the current manufacturer-data payload out as a BLE advert.
function setAdv(clicks, seq) {
    // Payload bytes that come after the 2-byte manufacturer id:
    //   [MAGIC, PUCK_ID, clicks, seq]
    var mdata = [MAGIC, PUCK_ID & 0xFF, clicks & 0xFF, seq & 0xFF];
    try {
        NRF.setAdvertising({}, {
            manufacturer:     MFR_ID,
            manufacturerData: mdata,
            interval:         ADV_INTERVAL_MS,
            showName:         false,
            connectable:      true   // keep connectable so IDE can still reach us
        });
    } catch (e) {
        // If something in the options isn't supported, fall back to the
        // simplest possible call so the Puck at least keeps advertising.
        console.log("setAdvertising error: " + e);
        try {
            NRF.setAdvertising({}, {
                manufacturer:     MFR_ID,
                manufacturerData: mdata
            });
        } catch (e2) {
            console.log("setAdvertising fallback error: " + e2);
        }
    }
}

function commitClicks() {
    clickTimer = null;
    var c = clickCount;
    clickCount = 0;
    if (c < 1) return;
    if (c > 3) c = 3;

    // Green LED feedback: blink c times.
    var i = 0;
    function blink() {
        if (i >= c) return;
        flash(LED2, 60);
        i++;
        setTimeout(blink, 140);
    }
    blink();

    sequence = (sequence + 1) & 0xFF;
    setAdv(c, sequence);
    console.log("ADV puck=" + PUCK_ID + " clicks=" + c + " seq=" + sequence);
}

function onPress() {
    clickCount++;
    flash(LED3, 25);  // blue = press acknowledged
    if (clickTimer) clearTimeout(clickTimer);
    clickTimer = setTimeout(commitClicks, CLICK_WINDOW_MS);
}

// ---- BOOT ------------------------------------------------------------------
// Run setup at top level (wrapped in try/catch) so it fires both when you
// click "Send to Espruino" AND after save()+reset. E.on('init') is NOT
// enough on its own: it only runs after a save()+boot, not on plain upload.

function runSetup() {
    // Remove any watches left over from a previous upload so we don't
    // accumulate duplicates after multiple "Send to Espruino" clicks.
    clearWatch();

    // Start with a default advert (clicks=0 -> gateway ignores it).
    setAdv(0, 0);

    // Watch the button.
    setWatch(onPress, BTN, {
        edge:     "rising",
        repeat:   true,
        debounce: 50
    });

    // Boot blink: one red flash to confirm we're running.
    flash(LED1, 200);
    console.log("Puck.js ready. PUCK_ID=" + PUCK_ID);
}

try {
    runSetup();
} catch (e) {
    console.log("runSetup error: " + e);
    // Three short red blinks = init failed (visually distinct from the
    // bootloader's continuous red blink).
    flash(LED1, 80);
    setTimeout(function () { flash(LED1, 80); }, 200);
    setTimeout(function () { flash(LED1, 80); }, 400);
}

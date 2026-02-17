/* Smart Shopping Cart 
   Features:
   - ESP8266 (NodeMCU) + RFID (serial)
   - I2C 16x2 LCD
   - Buzzer
   - Add items, Remove mode (press button then scan to remove an item)
   - Remove last item button
   - Blynk updates (V1..V5)
   - Payment QR (UPI) via V20 -> V21 (Image widget)
   - Debounce duplicate scans
*/

#define BLYNK_TEMPLATE_ID "TMPL3HNw-lwN5"
#define BLYNK_TEMPLATE_NAME "Smart Shopping Cart"
// #define BLYNK_AUTH_TOKEN "abcd1234xyz"

#define BLYNK_PRINT Serial

#include <ESP8266WiFi.h>
#include <BlynkSimpleEsp8266.h>
#include <LiquidCrystal_I2C.h>
#include <SoftwareSerial.h>
#include <Ticker.h>

// ---------------- USER CONFIG ----------------
char auth[] = "9niTgJ7FYERuFb1UTHmRVTX6Hf9w9sWt"; 
char ssid[] = "realme 11 5G";
char pass[] = "12345678";

// UPI config (change to your merchant/receiver UPI ID)
String UPI_ID = "smartcart@upi";
String STORE_NAME = "SmartCart";

// I2C LCD address (change if your module uses a different address)
#define LCD_ADDR 0x27
// ----------------------------------------------

/* PIN MAP (NodeMCU)
   D1 (GPIO5) - I2C SCL
   D2 (GPIO4) - I2C SDA
   D4 (GPIO2) - REMOVE MODE button (INPUT_PULLUP)
   D5 (GPIO14)- REMOVE LAST button (INPUT_PULLUP)
   D6 (GPIO12)- BUZZER (OUTPUT)
   D7 (GPIO13)- RFID RX (connect EM18 TX -> NodeMCU D7)
   D8 (GPIO15)- RFID TX param (not used by EM18)
*/

const int BUZZER_PIN = D6;
const int REMOVE_BUTTON_PIN = D3;    // press to enable remove mode
//const int REMOVE_LAST_PIN = D5;      // press to remove last item
const int RFID_RX_PIN = D7;
const int RFID_TX_PIN = D8;          // not physically used with EM18 but needed by SoftwareSerial

LiquidCrystal_I2C lcd(LCD_ADDR, 16, 2);
SoftwareSerial rfid(RFID_RX_PIN, RFID_TX_PIN); // rx, tx

BlynkTimer timer;

// Cart data structures
struct Item {
  String uid;
  String name;
  float price;
};

#define MAX_ITEMS 50
Item cart[MAX_ITEMS];
int cartCount = 0;
float cartTotal = 0.0;

/* 
RFID Tags

A37007F7B5F6Z
A37007EAA5CBZ
A3700775CD2CZ
A370083B1797Z
A37007FF546FZ

37007F7B5F6C
37007EAA5CBF
3700775CD2CE
370083B1797C
37007FF546FB
*/


// Catalog - replace UID strings with actual cleaned UIDs from your EM18 reader
struct CatalogEntry {
  const char *uid;
  const char *name;
  float price;
} catalog[] = {
  {"37007F7B5F6", "Adapter", 999.0},
  {"37007EAA5CB", "Gems", 10.0},
  {"3700775CD2C", "Cover", 100.0},
  {"370083B1797", "Pouch", 45.0},
  {"37007FF546F", "Biscuit", 50.0}
  // add your tags here...
};
const int CATALOG_SIZE = sizeof(catalog) / sizeof(catalog[0]);

// Remove mode
bool removeMode = false;

// Duplicate-scan protection
String lastUID = "";
unsigned long lastScanMillis = 0;
const unsigned long SCAN_DEBOUNCE_MS = 800; // ignore same UID scanned within this window

// ---------------- Helpers ----------------
void buzz(int ms) {
  digitalWrite(BUZZER_PIN, HIGH);
  delay(ms);
  digitalWrite(BUZZER_PIN, LOW);
}

// Simple URL encode for QR generator
String urlencode(const String &s) {
  String out = "";
  char buf[5];
  for (unsigned int i = 0; i < s.length(); i++) {
    char c = s.charAt(i);
    if ( (c >= '0' && c <= '9') ||
         (c >= 'A' && c <= 'Z') ||
         (c >= 'a' && c <= 'z') ||
         c == '-' || c == '_' || c == '.' || c == '~' ) {
      out += c;
    } else if (c == ' ') {
      out += '+';
    } else {
      sprintf(buf, "%%%02X", (uint8_t)c);
      out += buf;
    }
  }
  return out;
}

String cleanUID(String s) {
  // Keep hex/digits only (EM18 output varies; inspect your Serial Monitor)
  String out = "";
  s.trim();
  for (unsigned int i = 0; i < s.length(); ++i) {
    char c = s.charAt(i);
    if (isDigit(c) || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) out += c;
  }
  return out;
}

void updateBlynkAndLCDOverview() {
  // Update Blynk: V3 = total, V4 = item count, V5 = cart list
  Blynk.virtualWrite(V3, cartTotal);
  Blynk.virtualWrite(V4, cartCount);

  String list = "";
  for (int i = 0; i < cartCount; ++i) {
    list += String(i+1) + ". " + cart[i].name + " - Rs " + String(cart[i].price, 2) + "\n";
    if (i >= 20) { list += "..."; break; }
  }
  Blynk.virtualWrite(V5, list);

  // Small LCD summary
  lcd.clear();
  lcd.setCursor(0,0);
  if (cartCount > 0) {
    lcd.print(cart[cartCount-1].name);
  } else {
    lcd.print("Cart Empty");
  }
  lcd.setCursor(0,1);
  lcd.print("T:");
  lcd.print(cartTotal, 2);
  lcd.print(" C:");
  lcd.print(cartCount);
}

// Find catalog entry by uid
int findCatalogIndexByUID(const String &uid) {
  for (int i = 0; i < CATALOG_SIZE; ++i) {
    if (uid.equalsIgnoreCase(String(catalog[i].uid))) return i;
  }
  return -1;
}

// ---------------- Cart operations ----------------
void addItemToCart(const String &uid) {
  int idx = findCatalogIndexByUID(uid);
  String name = "Unknown";
  float price = 0.0;
  if (idx >= 0) {
    name = String(catalog[idx].name);
    price = catalog[idx].price;
  } else {
    // unknown tag; you may choose to ignore or add as unknown with price 0
    name = "Unknown";
    price = 0.0;
  }

  if (cartCount < MAX_ITEMS) {
    cart[cartCount].uid = uid;
    cart[cartCount].name = name;
    cart[cartCount].price = price;
    cartCount++;
    cartTotal += price;

    // Update LCD and Blynk
    lcd.clear();
    lcd.setCursor(0,0);
    lcd.print(name);
    lcd.setCursor(0,1);
    lcd.print("Rs ");
    lcd.print(price, 2);
    lcd.print(" T:");
    lcd.print(cartTotal, 2);

    Blynk.virtualWrite(V1, name);
    Blynk.virtualWrite(V2, price);
    updateBlynkAndLCDOverview();

    buzz(80);
    Serial.println("Added: " + name + " Rs " + String(price, 2) + " UID:" + uid);
  } else {
    lcd.clear();
    lcd.print("Cart Full!");
    buzz(240);
  }
}

void removeItemByUID(const String &uid) {
  int index = -1;
  for (int i = 0; i < cartCount; ++i) {
    if (cart[i].uid.equalsIgnoreCase(uid)) { index = i; break; }
  }

  if (index == -1) {
    lcd.clear();
    lcd.setCursor(0,0);
    lcd.print("Item Not Found");
    buzz(150);
    Serial.println("Remove failed: UID not in cart -> " + uid);
    return;
  }

  String removedName = cart[index].name;
  float removedPrice = cart[index].price;

  // shift items
  for (int i = index; i < cartCount - 1; ++i) cart[i] = cart[i+1];

  cartCount--;
  cartTotal -= removedPrice;
  if (cartTotal < 0) cartTotal = 0;

  lcd.clear();
  lcd.setCursor(0,0);
  lcd.print("Removed:");
  lcd.setCursor(0,1);
  lcd.print(removedName);

  updateBlynkAndLCDOverview();
  buzz(120);
  Serial.println("Removed: " + removedName + " Rs " + String(removedPrice,2));
}

// ---------------- RFID processing ----------------
void processRFID(const String &uid) {
  unsigned long now = millis();
  // Debounce identical scans
  if (uid == lastUID && (now - lastScanMillis) < SCAN_DEBOUNCE_MS) {
    Serial.println("Ignored duplicate scan: " + uid);
    return;
  }
  lastUID = uid;
  lastScanMillis = now;

  if (removeMode) {
    removeMode = false; // single-shot remove mode
    removeItemByUID(uid);
  } else {
    addItemToCart(uid);
  }
}

// Read from EM18 and handle
void checkRFID() {
  int countz=0;
  if (!rfid) return;
  if (rfid.available()) {
    String raw = "";
    unsigned long start = millis();
    // read until we stop getting bytes (small timeout)
    while (rfid.available() || (millis() - start) < 50) {
      while (rfid.available()) {
        char c = (char)rfid.read();
        raw += c;
        if (raw.length() == 12){
          Serial.println("RFID length: " + raw);
          String uid = cleanUID(raw);
          if (uid.length() > 0) {
            Serial.println("RFID raw: " + raw);
            Serial.println("Clean UID: " + uid);
            processRFID(uid);
          }
          
        }
        
        start = millis();
      }
      if ((millis() - start) > 200) break;
    }
    raw.trim();
    if (raw.length() == 0) return;
//    String uid = cleanUID(raw);
//    if (uid.length() > 0) {
//      Serial.println("RFID raw: " + raw);
//      Serial.println("Clean UID: " + uid);
//      processRFID(uid);
//    }
  }
}

// ---------------- Buttons / Polling ----------------
void checkButtons() {
  static bool lastRemoveBtn = HIGH;
  //static bool lastRemoveLastBtn = HIGH;

  bool curRemove = digitalRead(REMOVE_BUTTON_PIN);
 // bool curRemoveLast = digitalRead(REMOVE_LAST_PIN);

  // Remove mode button pressed (active LOW)
  if (curRemove == LOW && lastRemoveBtn == HIGH) {
    removeMode = true;
    lcd.clear();
    lcd.setCursor(0,0);
    lcd.print("REMOVE MODE ON");
    lcd.setCursor(0,1);
    lcd.print("Scan item to rm");
    buzz(200);
    Serial.println("Remove mode enabled: scan tag to remove an item");
    delay(150); // simple debounce
  }
  lastRemoveBtn = curRemove;
//
//  // Remove last button pressed
//  if (curRemoveLast == LOW){ // && lastRemoveLastBtn == HIGH) {
//    removeLastItem();
//    delay(150); // debounce
//  }
//  lastRemoveLastBtn = curRemoveLast;
}

// ---------------- Blynk handler: Payment QR (V20) -> V21 ----------------
BLYNK_WRITE(V20) {
  int v = param.asInt();
  if (v == 1) {
    // Build UPI string
    String upi = "upi://pay?pa=" + UPI_ID +
                 "&pn=" + urlencode(STORE_NAME) +
                 "&am=" + String(cartTotal, 2) +
                 "&cu=INR";

    // Use public QR generator
    String qrURL = "https://api.qrserver.com/v1/create-qr-code/?size=300x300&data=" + urlencode(upi);

    Blynk.virtualWrite(V21, qrURL);

    lcd.clear();
    lcd.setCursor(0,0);
    lcd.print("QR Ready!");
    lcd.setCursor(0,1);
    lcd.print("Pay Rs ");
    lcd.print(cartTotal, 2);

    Serial.println("Generated QR URL:");
    Serial.println(qrURL);
  }
}

// Optional: Clear cart via Blynk V10 (if you add a button)
BLYNK_WRITE(V10) {
  if (param.asInt() == 1) {
    cartCount = 0;
    cartTotal = 0.0;
    updateBlynkAndLCDOverview();
    lcd.clear();
    lcd.print("Cart Cleared");
    buzz(160);
    Serial.println("Cart cleared by Blynk");
  }
}

// ------------- Setup & Loop -------------
void setup() {
  Serial.begin(115200);
  delay(50);
  Serial.println("SmartCart starting...");

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  pinMode(REMOVE_BUTTON_PIN, INPUT_PULLUP);
  //pinMode(REMOVE_LAST_PIN, INPUT_PULLUP);

  // RFID
  rfid.begin(9600);

  // LCD
  lcd.begin();              // Initialize I2C LCD
  lcd.backlight();
  lcd.clear();
  lcd.setCursor(0,0);
  lcd.print("SmartCart Booting");
  lcd.setCursor(0,1);
  lcd.print("Connecting WiFi...");

  // Connect to Blynk (blocks until connected)
  Blynk.begin(auth, ssid, pass);

  lcd.clear();
  lcd.setCursor(0,0);
  lcd.print("SmartCart Ready");
  lcd.setCursor(0,1);
  lcd.print("Items:0 Total:0");

  // Periodic checks
  timer.setInterval(150L, checkRFID);    // poll RFID frequently
  timer.setInterval(200L, checkButtons); // poll buttons
  timer.setInterval(5000L, [](){          // periodic Blynk summary
    Blynk.virtualWrite(V3, cartTotal);
    Blynk.virtualWrite(V4, cartCount);
  });
}

void loop() {
  Blynk.run();
  timer.run();
  // also allow direct polling in case timers lag
  checkRFID();
  checkButtons();
}
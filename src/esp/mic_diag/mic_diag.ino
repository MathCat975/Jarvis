/*
  KY-038 diagnostic: prints the real voltage on GPIO34 several ways.
  - "hi"  = 0..3.3 V range (11 dB attenuation): can't see below ~0.15 V
  - "lo"  = 0..~0.95 V range (0 dB attenuation): sees small voltages
*/

#define MIC_PIN 34

void window(adc_attenuation_t att, int &mn, int &mx, int &avgMv) {
  analogSetPinAttenuation(MIC_PIN, att);
  analogRead(MIC_PIN);                         // settle after changing range
  mn = 99999; mx = -1;
  long sum = 0;
  const int N = 400;                           // ~50 ms
  for (int i = 0; i < N; i++) {
    int mv = analogReadMilliVolts(MIC_PIN);
    mn = min(mn, mv); mx = max(mx, mv); sum += mv;
    delayMicroseconds(125);
  }
  avgMv = sum / N;
}

void setup() {
  Serial.begin(115200);
  delay(500);
  analogReadResolution(12);
  Serial.println("\n=== KY-038 diagnostic ===");
}

void loop() {
  int hMin, hMax, hAvg, lMin, lMax, lAvg;
  window(ADC_11db, hMin, hMax, hAvg);
  window(ADC_0db,  lMin, lMax, lAvg);
  analogSetPinAttenuation(MIC_PIN, ADC_11db);
  int raw = analogRead(MIC_PIN);
  Serial.printf("t=%6lu  raw=%4d | hi-range avg=%4d mV (min %4d max %4d) | lo-range avg=%4d mV (min %4d max %4d)\n",
                millis() / 1000, raw, hAvg, hMin, hMax, lAvg, lMin, lMax);
  delay(150);
}

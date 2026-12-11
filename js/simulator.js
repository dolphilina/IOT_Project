(function () {
  'use strict';

  var GH = (window.GH = window.GH || {});
  var CFG = GH.CONFIG;

  var simTimer = null;
  var lowWaterAlertActive = false;
  var simPhase = 0;
  var dosing = false;
  var fanForHeat = false;
  var fanForHumidity = false;
  var lastAutoDoseAt = 0;
  var AUTO_DOSE_PAUSE_MS = 20000; // simulator time is compressed (ESP32 waits 30 min)

  function clamp(val, min, max) {
    return Math.max(min, Math.min(max, val));
  }

  /**
   * Hysteresis-based automatic greenhouse control with dry-run water interlock.
   */
  function evaluateAutoControl(telemetry, currentActuators, thresholds) {
    var next = Object.assign({}, currentActuators);
    var lowWater = telemetry.waterLevel <= thresholds.waterMinSafe;

    // Safety interlock alert tracking (log once per state transition)
    if (lowWater && !lowWaterAlertActive) {
      lowWaterAlertActive = true;
      GH.State.addLog(
        'alert',
        'БЛОКИРОВКА: Уровень воды (' +
          telemetry.waterLevel +
          '%) ≤ порога (' +
          thresholds.waterMinSafe +
          '%). Насос отключён.'
      );
    } else if (!lowWater && lowWaterAlertActive) {
      lowWaterAlertActive = false;
      GH.State.addLog('ok', 'Уровень воды в баке восстановлен (' + telemetry.waterLevel + '%). Блокировка снята.');
    }

    // 1. Pump (GPIO 18): not switched here, water is given in portions (see dose())
    next.pump = currentActuators.pump;

    // 2. Grow LED (GPIO 25): lamp follows the schedule from thresholds (lampFrom..lampTo)
    next.light = GH.PlantCare ? GH.PlantCare.lampOnAt(new Date().getHours(), thresholds) : true;

    // 3. Fan (GPIO 26), same as ESP32: overheating always, high humidity only while the lamp is off
    if (telemetry.airTemp > thresholds.tempMax) fanForHeat = true;
    else if (telemetry.airTemp <= thresholds.tempMax - 2) fanForHeat = false;
    if (telemetry.airHumidity > thresholds.humMax) fanForHumidity = true;
    else if (telemetry.airHumidity <= thresholds.humMax - 5) fanForHumidity = false;
    next.fan = fanForHeat || (fanForHumidity && !next.light);

    // 4. Humidifier (GPIO 23)
    if (telemetry.airHumidity < thresholds.humMin) {
      next.humidifier = true;
    } else if (telemetry.airHumidity >= thresholds.humMin + 10) {
      next.humidifier = false;
    }
    if (next.humidifier) next.fan = false;

    return next;
  }

  function applyAutoIfEnabled() {
    // With a real ESP32 the board runs the automation itself; the site only shows its state.
    if (GH.State.settings.source === 'mqtt') return false;
    if (GH.State.mode !== 'auto') return false;

    var t = GH.State.telemetry;
    var th = GH.State.thresholds;
    var next = evaluateAutoControl(t, GH.State.actuators, th);
    if (dosing) next.light = false; // lamp gives way to the pump
    var changed = GH.State.setAllActuators(next, false);

    // Dry soil: one portion of water, then a pause
    if (
      !dosing &&
      t.soilMoisture < th.soilMin &&
      t.waterLevel > th.waterMinSafe &&
      Date.now() - lastAutoDoseAt > AUTO_DOSE_PAUSE_MS
    ) {
      lastAutoDoseAt = Date.now();
      dose('auto');
    }
    return changed;
  }

  /**
   * One portion of water, like on ESP32: lamp off, 0.4 s later pump for 1 s, then lamp back.
   * Returns { ok, reason }.
   */
  function dose(origin) {
    var t = GH.State.telemetry;
    if (t.waterLevel <= GH.State.thresholds.waterMinSafe) return { ok: false, reason: 'low_water' };
    if (dosing) return { ok: false, reason: 'busy' };

    dosing = true;
    var lampWasOn = GH.State.actuators.light;
    GH.State.setAllActuators({ light: false }, true);

    setTimeout(function () {
      GH.State.setAllActuators({ pump: true }, true);
      var cur = GH.State.telemetry;
      GH.State.updateTelemetry(
        {
          airTemp: cur.airTemp,
          airHumidity: cur.airHumidity,
          soilMoisture: clamp(cur.soilMoisture + 7, 5, 95),
          waterLevel: clamp(cur.waterLevel - 2, 0, 100),
          lightLevel: cur.lightLevel
        },
        true
      );
      GH.State.addLog('ok', (origin === 'auto' ? '[Авто] ' : '') + 'Насос: подана порция воды (1 с)');

      setTimeout(function () {
        dosing = false;
        GH.State.setAllActuators({ pump: false, light: lampWasOn }, true);
        applyAutoIfEnabled();
      }, 1000);
    }, 400);

    return { ok: true };
  }

  function simTick() {
    if (GH.State.settings.source !== 'sim') return;

    simPhase += 0.18;
    var cur = GH.State.telemetry;
    var act = GH.State.actuators;

    var ambientTemp = 22.8 + Math.sin(simPhase * 0.25) * 1.4;

    var nextTemp = cur.airTemp + (ambientTemp - cur.airTemp) * 0.05 + (Math.random() - 0.5) * 0.22;
    var nextHum = cur.airHumidity + (58 - cur.airHumidity) * 0.04 + (Math.random() - 0.5) * 0.8;
    var nextSoil = cur.soilMoisture - 0.35 + (Math.random() - 0.5) * 0.25;
    var nextWater = cur.waterLevel;
    // light level estimated from the grow lamp: rises to 100% when on, falls to 20% background when off
    var lightTarget = act.light ? 100 : 20;
    var nextLight = cur.lightLevel + (lightTarget - cur.lightLevel) * (act.light ? 0.35 : 0.25);

    if (act.fan) {
      nextTemp -= 0.4;
      nextHum -= 1.4;
    }
    if (act.humidifier) {
      nextHum += 2.8; // humidifier has its own reservoir, tank level is not used
    }

    GH.State.updateTelemetry(
      {
        airTemp: clamp(nextTemp, 5, 48),
        airHumidity: clamp(nextHum, 15, 98),
        soilMoisture: clamp(nextSoil, 5, 95),
        waterLevel: clamp(nextWater, 0, 100),
        lightLevel: clamp(nextLight, 0, 100)
      },
      true
    );

    applyAutoIfEnabled();
  }

  function startSimulator() {
    if (simTimer) clearInterval(simTimer);
    simTimer = setInterval(simTick, CFG.SIM_TICK_MS);
    applyAutoIfEnabled();
  }

  function stopSimulator() {
    if (simTimer) {
      clearInterval(simTimer);
      simTimer = null;
    }
  }

  function refillWaterTank() {
    var cur = GH.State.telemetry;
    GH.State.updateTelemetry(
      {
        airTemp: cur.airTemp,
        airHumidity: cur.airHumidity,
        soilMoisture: cur.soilMoisture,
        waterLevel: 100,
        lightLevel: cur.lightLevel
      },
      true
    );
    GH.State.addLog('ok', 'Бак для воды пополнен до 100% (симулятор)');
    applyAutoIfEnabled();
  }

  GH.Controller = {
    evaluateAutoControl: evaluateAutoControl,
    applyAutoIfEnabled: applyAutoIfEnabled
  };

  GH.Simulator = {
    start: startSimulator,
    stop: stopSimulator,
    tick: simTick,
    refillWaterTank: refillWaterTank,
    dose: dose
  };
})();

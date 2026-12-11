(function () {
  'use strict';

  var GH = (window.GH = window.GH || {});


  /**
   * Care profiles: desired conditions for common greenhouse crops.
   * temp: air °C, hum: air humidity %, soil: soil moisture %, light: hours of light per day,
   * pauseH: auto mode gives a portion of water not more often than once per pauseH hours.
   */
  var PROFILES = [
    {
      id: 'basil',
      pauseH: 24,
      title: 'Базилик',
      match: ['базилик', 'basil', 'ocimum'],
      temp: [20, 26],
      hum: [40, 60],
      soil: [40, 60],
      light: { hours: 14, from: 7 },
      watering: 'раз в 1–2 дня, под корень',
      tips: [
        'Прищипывайте верхушки и бутоны: куст станет гуще, листья не огрубеют.',
        'Ниже 12 °C базилик чернеет: не ставьте у холодного окна.',
        'Поливайте утром под корень, листья лучше не мочить.'
      ]
    },
    {
      id: 'tomato',
      pauseH: 48,
      title: 'Томат',
      match: ['томат', 'помидор', 'tomato', 'lycopersicum'],
      temp: [20, 27],
      hum: [50, 65],
      soil: [50, 70],
      light: { hours: 14, from: 7 },
      watering: 'раз в 2–3 дня, обильно',
      tips: [
        'Слегка встряхивайте цветущие кисти: так томаты опыляются в теплице.',
        'Удаляйте пасынки и подвязывайте стебель.',
        'Высокая влажность воздуха вызывает фитофтору: проветривайте.'
      ]
    },
    {
      id: 'strawberry',
      pauseH: 48,
      title: 'Клубника',
      match: ['клубник', 'земляник', 'strawberr', 'fragaria'],
      temp: [18, 25],
      hum: [60, 75],
      soil: [50, 70],
      light: { hours: 14, from: 7 },
      watering: 'раз в 2–3 дня, под корень',
      tips: [
        'Поливайте под куст: мокрые ягоды и листья гниют.',
        'Удаляйте усы, если нужен урожай, а не рассада.',
        'Во время цветения опыляйте кисточкой: в теплице нет пчёл.'
      ]
    },
    {
      id: 'cucumber',
      pauseH: 12,
      title: 'Огурец',
      match: ['огур', 'cucumber', 'cucumis'],
      temp: [22, 30],
      hum: [70, 85],
      soil: [60, 80],
      light: { hours: 12, from: 8 },
      watering: 'ежедневно, тёплой водой',
      tips: [
        'Холодная вода (ниже 20 °C) вызывает горечь и болезни корней.',
        'Огурцу нужна опора: подвязывайте плети вверх.',
        'Любит влажный воздух: увлажнитель ему на пользу.'
      ]
    },
    {
      id: 'pepper',
      pauseH: 48,
      title: 'Перец',
      match: ['перец', 'pepper', 'capsicum'],
      temp: [21, 28],
      hum: [60, 70],
      soil: [50, 70],
      light: { hours: 14, from: 7 },
      watering: 'раз в 2–3 дня',
      tips: [
        'Не любит пересыхания почвы: следите за влажностью.',
        'При температуре ниже 15 °C перестаёт расти.',
        'Первый (коронный) бутон лучше удалить: куст будет сильнее.'
      ]
    },
    {
      id: 'lettuce',
      pauseH: 24,
      title: 'Салат',
      match: ['салат', 'lettuce', 'lactuca', 'руккол', 'arugula'],
      temp: [15, 22],
      hum: [50, 70],
      soil: [50, 70],
      light: { hours: 12, from: 8 },
      watering: 'раз в 1–2 дня',
      tips: [
        'В жару выше 25 °C салат стрелкуется и горчит.',
        'Почва должна быть равномерно влажной.',
        'Срезайте внешние листья, сердцевина продолжит расти.'
      ]
    },
    {
      id: 'mint',
      pauseH: 24,
      title: 'Мята',
      match: ['мят', 'mint', 'mentha', 'мелисс'],
      temp: [18, 25],
      hum: [50, 70],
      soil: [55, 75],
      light: { hours: 12, from: 8 },
      watering: 'раз в 1–2 дня',
      tips: [
        'Мята быстро разрастается: срезайте побеги чаще.',
        'Переносит полутень, но с лампой листья ароматнее.'
      ]
    },
    {
      id: 'greens',
      pauseH: 48,
      title: 'Зелень (петрушка, укроп)',
      match: ['петруш', 'укроп', 'кинз', 'parsley', 'dill', 'зелень'],
      temp: [16, 24],
      hum: [50, 70],
      soil: [45, 65],
      light: { hours: 12, from: 8 },
      watering: 'раз в 2 дня',
      tips: [
        'Срезайте зелень регулярно, не давая ей зацвести.',
        'Укроп не любит пересадку: сейте сразу на место.'
      ]
    },
    {
      id: 'microgreens',
      pauseH: 12,
      title: 'Микрозелень',
      match: ['микрозелен', 'microgreen', 'ростк'],
      temp: [18, 24],
      hum: [50, 60],
      soil: [55, 75],
      light: { hours: 14, from: 7 },
      watering: 'ежедневно, понемногу',
      tips: ['Срезайте на 7–14 день, когда появятся первые настоящие листья.', 'Не переливайте: появится плесень.']
    }
  ];

  var GENERIC = {
    id: 'generic',
    pauseH: 24,
    title: 'Общие нормы',
    match: [],
    temp: [18, 26],
    hum: [40, 70],
    soil: [40, 60],
    light: { hours: 12, from: 8 },
    watering: 'когда верхние 1–2 см почвы подсохли',
    tips: [
      'Укажите вид растения (например, «Базилик»), чтобы получить точные нормы.',
      'Поливайте под корень и не оставляйте воду в поддоне.'
    ]
  };

  function profileFor(plant) {
    var text = ((plant && plant.name) || '') + ' ' + ((plant && plant.species) || '');
    text = text.toLowerCase();
    for (var i = 0; i < PROFILES.length; i++) {
      for (var j = 0; j < PROFILES[i].match.length; j++) {
        if (text.indexOf(PROFILES[i].match[j]) !== -1) return PROFILES[i];
      }
    }
    return GENERIC;
  }

  function hh(h) {
    return (h < 10 ? '0' : '') + h + ':00';
  }

  function lightWindow(p) {
    var to = (p.light.from + p.light.hours) % 24;
    return hh(p.light.from) + '–' + hh(to);
  }

  function lampOnAt(hour, th) {
    var from = Number(th.lampFrom);
    var to = Number(th.lampTo) % 24;
    if (from === to) return false;
    if (from < to) return hour >= from && hour < to;
    return hour >= from || hour < to; // over midnight
  }

  function lampHours(th) {
    var h = (Number(th.lampTo) - Number(th.lampFrom) + 24) % 24;
    return h;
  }

  // Thresholds that make auto mode keep this plant's watering, humidity and light time
  function toThresholds(p) {
    return {
      humMin: p.hum[0],
      humMax: p.hum[1],
      soilMin: p.soil[0],
      soilMax: p.soil[1],
      lampFrom: p.light.from,
      lampTo: (p.light.from + p.light.hours) % 24,
      waterPauseH: p.pauseH
    };
  }

  function isApplied(p, th) {
    var want = toThresholds(p);
    return Object.keys(want).every(function (k) {
      return Number(th[k]) === Number(want[k]);
    });
  }

  function num(v) {
    return typeof v === 'number' && !Number.isNaN(v);
  }

  /**
   * Recommendations for the current greenhouse conditions.
   * Returns [{ level: 'ok' | 'warn' | 'info', text }], problems first.
   */
  function evaluate(plant, t, th) {
    var p = profileFor(plant);
    var out = [];
    t = t || {};
    th = th || { lampFrom: 8, lampTo: 22 };

    if (num(t.airTemp)) {
      if (t.airTemp < p.temp[0]) {
        out.push({ level: 'warn', text: 'Холодно: ' + t.airTemp + ' °C при норме ' + p.temp[0] + '–' + p.temp[1] + ' °C. Уберите сквозняк, закройте теплицу.' });
      } else if (t.airTemp > p.temp[1]) {
        out.push({ level: 'warn', text: 'Жарко: ' + t.airTemp + ' °C при норме ' + p.temp[0] + '–' + p.temp[1] + ' °C. Включите вентиляцию.' });
      } else {
        out.push({ level: 'ok', text: 'Температура в норме (' + t.airTemp + ' °C).' });
      }
    }

    if (num(t.airHumidity)) {
      if (t.airHumidity < p.hum[0]) {
        out.push({ level: 'warn', text: 'Сухой воздух: ' + t.airHumidity + '% при норме ' + p.hum[0] + '–' + p.hum[1] + '%. Включите увлажнитель.' });
      } else if (t.airHumidity > p.hum[1]) {
        out.push({ level: 'warn', text: 'Слишком влажно: ' + t.airHumidity + '% при норме ' + p.hum[0] + '–' + p.hum[1] + '%. Проветрите.' });
      } else {
        out.push({ level: 'ok', text: 'Влажность воздуха в норме (' + t.airHumidity + '%).' });
      }
    }

    if (num(t.soilMoisture)) {
      if (t.soilMoisture < p.soil[0]) {
        out.push({ level: 'warn', text: 'Почва сухая: ' + t.soilMoisture + '% при норме ' + p.soil[0] + '–' + p.soil[1] + '%. Подайте порцию воды.' });
      } else if (t.soilMoisture > p.soil[1]) {
        out.push({ level: 'warn', text: 'Почва переувлажнена: ' + t.soilMoisture + '% при норме ' + p.soil[0] + '–' + p.soil[1] + '%. Пропустите полив.' });
      } else {
        out.push({ level: 'ok', text: 'Влажность почвы в норме (' + t.soilMoisture + '%).' });
      }
    }

    var lh = lampHours(th);
    var lampText = hh(Number(th.lampFrom)) + '–' + hh(Number(th.lampTo) % 24);
    if (p.light.hours > lh) {
      out.push({ level: 'info', text: 'Нужно ' + p.light.hours + ' ч света, фитолампа горит ' + lh + ' ч (' + lampText + ').' });
    } else if (lh - p.light.hours >= 4) {
      out.push({ level: 'info', text: 'Лампа горит ' + lh + ' ч (' + lampText + '), растению хватит ' + p.light.hours + ' ч.' });
    } else {
      out.push({ level: 'ok', text: 'Света хватает: нужно ' + p.light.hours + ' ч, лампа даёт ' + lh + ' ч.' });
    }

    var rank = { warn: 0, info: 1, ok: 2 };
    out.sort(function (a, b) {
      return rank[a.level] - rank[b.level];
    });
    return out;
  }

  GH.PlantCare = {
    profileFor: profileFor,
    lightWindow: lightWindow,
    evaluate: evaluate,
    lampOnAt: lampOnAt,
    toThresholds: toThresholds,
    isApplied: isApplied
  };
})();

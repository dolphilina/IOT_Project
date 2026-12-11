(function () {
  'use strict';

  var GH = (window.GH = window.GH || {});

  // Grow lamp schedule in auto mode (keep in sync with LAMP_START_HOUR / LAMP_END_HOUR in src/main.cpp)
  var LAMP_FROM = 8;
  var LAMP_TO = 22;

  /**
   * Care profiles: desired conditions for common greenhouse crops.
   * temp: air °C, hum: air humidity %, soil: soil moisture %, light: hours of light per day.
   */
  var PROFILES = [
    {
      id: 'basil',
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

  function num(v) {
    return typeof v === 'number' && !Number.isNaN(v);
  }

  /**
   * Recommendations for the current greenhouse conditions.
   * Returns [{ level: 'ok' | 'warn' | 'info', text }], problems first.
   */
  function evaluate(plant, t) {
    var p = profileFor(plant);
    var out = [];
    t = t || {};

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

    var lampHours = LAMP_TO - LAMP_FROM;
    if (p.light.hours > lampHours) {
      out.push({ level: 'info', text: 'Нужно ' + p.light.hours + ' ч света, фитолампа горит ' + lampHours + ' ч (' + hh(LAMP_FROM) + '–' + hh(LAMP_TO) + ').' });
    } else {
      out.push({ level: 'ok', text: 'Света хватает: нужно ' + p.light.hours + ' ч, лампа даёт ' + lampHours + ' ч.' });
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
    evaluate: evaluate
  };
})();

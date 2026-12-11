// Widget ThingsBoard "Latest values": lưới 8 load cell của bàn cân + tổng + thanh trái/phải.
// Khóa dữ liệu cần thêm (tên có thể có tiền tố bancan01_, widget tự nhận theo đuôi):
//   cell1_kg … cell8_kg, weight_left_kg, weight_right_kg, weight_total_kg
// Bố cục theo bàn cân: hàng trên = mũi (S8 S7 | S6 S5), hàng dưới = gót (S2 S1 | S4 S3);
// tấm trái = S1, S2, S7, S8; tấm phải = S3–S6 (khớp O_TRAI / O_PHAI trong node_c/cau_hinh.h).
self.onInit = function () {
  var root = self.ctx.$container[0].querySelector('.ban-can');
  var h = '<div class="tong"></div><div class="luoi">';
  [8, 7].forEach(function (n) { h += '<div class="o" data-s="' + n + '"><small>S' + n + '</small><b></b></div>'; });
  h += '<div class="khe"></div>';
  [6, 5].forEach(function (n) { h += '<div class="o" data-s="' + n + '"><small>S' + n + '</small><b></b></div>'; });
  [2, 1].forEach(function (n) { h += '<div class="o" data-s="' + n + '"><small>S' + n + '</small><b></b></div>'; });
  [4, 3].forEach(function (n) { h += '<div class="o" data-s="' + n + '"><small>S' + n + '</small><b></b></div>'; });
  h += '</div><div class="lr"><span class="l"></span><div class="thanh"><i></i></div><span class="r"></span></div>';
  root.innerHTML = h;
  self.root = root;
};

function mauO(kg, tong) {
  // so với mức đều (tổng/8): đều = xanh lá, gấp ~1,8 lần = đỏ
  var r = kg / Math.max(tong / 8, 0.5);
  var f = Math.min(Math.max((r - 0.5) / 1.5, 0), 1);
  return 'hsl(' + Math.round(120 - f * 120) + ',55%,40%)';
}

self.onDataUpdated = function () {
  var v = {};
  (self.ctx.data || []).forEach(function (d) {
    if (!d.data || !d.data.length) return;
    var name = d.dataKey.name.replace(/^.*?(cell\d_kg|weight_\w+)$/, '$1');
    v[name] = Number(d.data[d.data.length - 1][1]);
  });
  var cells = [];
  for (var i = 1; i <= 8; i++) cells[i] = isFinite(v['cell' + i + '_kg']) ? v['cell' + i + '_kg'] : 0;
  var tong = isFinite(v.weight_total_kg) ? v.weight_total_kg : cells.reduce(function (a, b) { return a + (b || 0); }, 0);
  var l = isFinite(v.weight_left_kg) ? v.weight_left_kg : 0;
  var r = isFinite(v.weight_right_kg) ? v.weight_right_kg : 0;
  var root = self.root;
  root.querySelector('.tong').textContent = 'TOTAL WEIGHT: ' + tong.toFixed(1) + ' KG';
  root.querySelectorAll('.o').forEach(function (o) {
    var kg = cells[+o.dataset.s];
    o.querySelector('b').textContent = kg.toFixed(1) + ' kg';
    o.style.background = mauO(kg, tong);
  });
  root.querySelector('.l').textContent = 'L: ' + l.toFixed(1);
  root.querySelector('.r').textContent = 'R: ' + r.toFixed(1);
  root.querySelector('.thanh i').style.width = (l + r > 0 ? (100 * l) / (l + r) : 50) + '%';
};

self.onDestroy = function () {};

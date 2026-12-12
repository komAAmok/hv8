"""The 2D canvas is a compute backend, not a surface.

Every assertion here compares a NUMBER the rasteriser produced against a value
that follows from the drawing operation, not from a snapshot. That is the point:
a stub can return the right shape forever and never notice it is not
computing, and the values are also what a fingerprinting page reads.
"""

import pytest


class TestRasterPixels:
    def test_fill_rect_writes_the_requested_colour(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 4; c.height = 4;
              var x = c.getContext('2d');
              x.fillStyle = '#ff8800';
              x.fillRect(0, 0, 4, 4);
              var d = x.getImageData(0, 0, 4, 4).data;
              return [d[0], d[1], d[2], d[3]].join(',');
            })()
        """) == "255,136,0,255"

    def test_untouched_pixels_are_transparent_black(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 4; c.height = 4;
              var x = c.getContext('2d');
              x.fillRect(0, 0, 2, 2);
              var d = x.getImageData(3, 3, 1, 1).data;
              return [d[0], d[1], d[2], d[3]].join(',');
            })()
        """) == "0,0,0,0"

    def test_path_fill_covers_only_the_interior(self, session):
        # A right triangle: the point near the hypotenuse corner is inside, the
        # point across the diagonal is not. A bounding box would call both
        # inside, which is why this is asserted at a coordinate rather than by
        # area.
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 8; c.height = 8;
              var x = c.getContext('2d');
              x.beginPath(); x.moveTo(0,0); x.lineTo(8,0); x.lineTo(0,8);
              x.closePath();
              x.fillStyle = '#00ff00';
              x.fill();
              function px(i, j) {
                var d = x.getImageData(i, j, 1, 1).data;
                return d[3];
              }
              return [px(1,1), px(6,6)].join(',');
            })()
        """) == "255,0"

    def test_global_alpha_composites_rather_than_replaces(self, session):
        # Half-alpha red over opaque white is (255,127,127): the source-over
        # formula, not the source colour.
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 2; c.height = 2;
              var x = c.getContext('2d');
              x.fillStyle = '#ffffff'; x.fillRect(0, 0, 2, 2);
              x.globalAlpha = 0.5;
              x.fillStyle = '#ff0000'; x.fillRect(0, 0, 2, 2);
              var d = x.getImageData(0, 0, 1, 1).data;
              return [d[0], d[1], d[2], d[3]].join(',');
            })()
        """) == "255,128,128,255"

    def test_rgba_fillstyle_keeps_its_own_alpha(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 2; c.height = 2;
              var x = c.getContext('2d');
              x.fillStyle = 'rgba(0, 0, 255, 0.5)';
              x.fillRect(0, 0, 2, 2);
              var d = x.getImageData(0, 0, 1, 1).data;
              return d[3];
            })()
        """) == 128

    def test_clear_rect_restores_transparency(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 4; c.height = 4;
              var x = c.getContext('2d');
              x.fillStyle = '#123456'; x.fillRect(0, 0, 4, 4);
              x.clearRect(0, 0, 2, 2);
              var inside = x.getImageData(0, 0, 1, 1).data[3];
              var outside = x.getImageData(3, 3, 1, 1).data[3];
              return [inside, outside].join(',');
            })()
        """) == "0,255"

    def test_linear_gradient_interpolates(self, session):
        # Sampling is at pixel centres, so the first pixel of a 0..16 gradient is
        # at t = 0.5/16: red is 247, not 255. That is the same convention a
        # browser uses, and asserting the exact value keeps it honest rather
        # than merely "monotonic".
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 16; c.height = 1;
              var x = c.getContext('2d');
              var g = x.createLinearGradient(0, 0, 16, 0);
              g.addColorStop(0, '#ff0000');
              g.addColorStop(1, '#0000ff');
              x.fillStyle = g;
              x.fillRect(0, 0, 16, 1);
              var left = x.getImageData(0, 0, 1, 1).data;
              var mid = x.getImageData(8, 0, 1, 1).data;
              var right = x.getImageData(15, 0, 1, 1).data;
              return [left[0], left[2], mid[0], mid[2],
                      right[0] < 16, right[2] > 240].join(',');
            })()
        """) == "247,8,120,135,true,true"

    def test_stroke_draws_around_the_path_not_through_it(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 16; c.height = 16;
              var x = c.getContext('2d');
              x.beginPath(); x.moveTo(2, 2); x.lineTo(14, 2);
              x.lineWidth = 4; x.strokeStyle = '#ffffff'; x.stroke();
              var onLine = x.getImageData(8, 2, 1, 1).data[3];
              var far = x.getImageData(8, 12, 1, 1).data[3];
              return [onLine, far].join(',');
            })()
        """) == "255,0"

    def test_dash_pattern_leaves_gaps(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 32; c.height = 4;
              var x = c.getContext('2d');
              x.beginPath(); x.moveTo(0, 2); x.lineTo(32, 2);
              x.lineWidth = 2; x.strokeStyle = '#ffffff';
              x.setLineDash([4, 4]);
              x.stroke();
              var on = x.getImageData(1, 2, 1, 1).data[3];
              var off = x.getImageData(6, 2, 1, 1).data[3];
              return [on, off].join(',');
            })()
        """) == "255,0"

    def test_transform_moves_the_geometry(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 8; c.height = 8;
              var x = c.getContext('2d');
              x.translate(4, 4);
              x.fillStyle = '#ffffff'; x.fillRect(0, 0, 4, 4);
              var before = x.getImageData(1, 1, 1, 1).data[3];
              var after = x.getImageData(5, 5, 1, 1).data[3];
              return [before, after].join(',');
            })()
        """) == "0,255"

    def test_save_and_restore_round_trip_the_transform(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 8; c.height = 8;
              var x = c.getContext('2d');
              x.save();
              x.translate(4, 4);
              x.restore();
              x.fillStyle = '#ffffff'; x.fillRect(0, 0, 2, 2);
              return x.getImageData(0, 0, 1, 1).data[3];
            })()
        """) == 255

    def test_draw_image_copies_pixels(self, session):
        assert session.eval("""
            (function () {
              var a = document.createElement('canvas');
              a.width = 2; a.height = 2;
              var ax = a.getContext('2d');
              ax.fillStyle = '#ff0000'; ax.fillRect(0, 0, 2, 2);
              var b = document.createElement('canvas');
              b.width = 4; b.height = 4;
              var bx = b.getContext('2d');
              bx.drawImage(a, 0, 0, 4, 4);
              var d = bx.getImageData(2, 2, 1, 1).data;
              return [d[0], d[1], d[2], d[3]].join(',');
            })()
        """) == "255,0,0,255"

    def test_hit_testing_agrees_with_the_pixels(self, session):
        # Two paths to the same fact must not disagree: this is the consistency
        # rule the G5 gate exists for, applied to the rasteriser.
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 8; c.height = 8;
              var x = c.getContext('2d');
              x.beginPath(); x.moveTo(0,0); x.lineTo(8,0); x.lineTo(0,8);
              x.closePath();
              var filled = x.isPointInPath(2, 2);
              var empty = x.isPointInPath(6, 6);
              x.fillStyle = '#00ff00'; x.fill();
              var pixelIn = x.getImageData(2, 2, 1, 1).data[3] > 0;
              var pixelOut = x.getImageData(6, 6, 1, 1).data[3] > 0;
              return [filled === pixelIn, empty === pixelOut].join(',');
            })()
        """) == "true,true"

    def test_stroke_hit_testing_honours_the_dash(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 32; c.height = 4;
              var x = c.getContext('2d');
              x.beginPath(); x.moveTo(0, 2); x.lineTo(32, 2);
              x.lineWidth = 2; x.setLineDash([4, 4]);
              return [x.isPointInStroke(1, 2), x.isPointInStroke(6, 2)].join(',');
            })()
        """) == "true,false"


class TestPngOutput:
    def test_to_data_url_produces_a_real_png(self, session):
        # The signature and IHDR dimensions are read out of the produced bytes.
        # A synthetic header would pass a length check; these are the actual
        # fields a decoder parses.
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 3; c.height = 5;
              var data = c.toDataURL();
              var raw = atob(data.slice(data.indexOf(',') + 1));
              return [raw.charCodeAt(0), raw.charCodeAt(1), raw.charCodeAt(2),
                      raw.charCodeAt(3), data.indexOf('image/png') > 0].join(',');
            })()
        """) == "137,80,78,71,true"

    def test_png_dimensions_match_the_canvas(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 7; c.height = 3;
              var data = c.toDataURL();
              var raw = atob(data.slice(data.indexOf(',') + 1));
              function u32(i) {
                return ((raw.charCodeAt(i) << 24) >>> 0) +
                       (raw.charCodeAt(i+1) << 16) +
                       (raw.charCodeAt(i+2) << 8) + raw.charCodeAt(i+3);
              }
              return [u32(16), u32(20)].join(',');
            })()
        """) == "7,3"

    def test_a_blank_canvas_compresses_instead_of_storing_every_pixel(self, session):
        # A stored-block encoder produces roughly 4 bytes per pixel; zlib brings
        # a blank surface to a handful. Comparing dataURL.length is a one-line
        # probe, so the size has to be the size a real encoder produces.
        size = session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 300; c.height = 150;
              return c.toDataURL().length;
            })()
        """)
        assert size < 3000, size

    def test_zero_size_canvas_has_no_image(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 0; c.height = 0;
              return c.toDataURL();
            })()
        """) == "data:,"

    def test_drawing_changes_the_encoded_bytes(self, session):
        # Two different drawings must not produce the same file.
        assert session.eval("""
            (function () {
              var a = document.createElement('canvas');
              a.width = 8; a.height = 8;
              var ax = a.getContext('2d');
              ax.fillStyle = '#ff0000'; ax.fillRect(0, 0, 8, 8);
              var b = document.createElement('canvas');
              b.width = 8; b.height = 8;
              var bx = b.getContext('2d');
              bx.fillStyle = '#0000ff'; bx.fillRect(0, 0, 8, 8);
              return a.toDataURL() !== b.toDataURL();
            })()
        """) is True


class TestCanvasStateMachine:
    def test_one_context_kind_per_canvas(self, session):
        # A second getContext for a different kind returns null in a browser.
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              var first = c.getContext('2d');
              return [first === c.getContext('2d'), c.getContext('webgl')].join(',');
            })()
        """) == "true,"

    def test_width_change_resets_the_surface(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              c.width = 4; c.height = 4;
              var x = c.getContext('2d');
              x.fillStyle = '#ffffff'; x.fillRect(0, 0, 4, 4);
              var before = x.getImageData(0, 0, 1, 1).data[3];
              c.width = 4;
              var after = x.getImageData(0, 0, 1, 1).data[3];
              return [before, after].join(',');
            })()
        """) == "255,0"

    def test_styles_round_trip_and_reject_invalid_values(self, session):
        assert session.eval("""
            (function () {
              var c = document.createElement('canvas');
              var x = c.getContext('2d');
              x.fillStyle = '#ff0000';
              var kept = x.fillStyle;
              x.fillStyle = 'not-a-colour';
              var stillKept = x.fillStyle;
              x.lineWidth = -5;
              return [kept, stillKept, x.lineWidth].join(',');
            })()
        """) == "#ff0000,#ff0000,0"

    def test_line_dash_round_trips(self, session):
        assert session.eval("""
            (function () {
              var x = document.createElement('canvas').getContext('2d');
              x.setLineDash([5, 3]);
              return x.getLineDash().join(',');
            })()
        """) == "5,3"

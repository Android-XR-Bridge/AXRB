package axrb.test.views;

import android.graphics.Bitmap;
import android.graphics.BitmapShader;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.ComposeShader;
import android.graphics.LinearGradient;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.PorterDuffXfermode;
import android.graphics.RadialGradient;
import android.graphics.RectF;
import android.graphics.Shader;

/** ComposeShader, and Shader.TileMode.DECAL. What they paint is worked out from their documentation. */
final class MixedShaders extends Checks {
    private static final int RED = 0xffff0000, GREEN = 0xff00ff00, BACK = 0xff2060c0;
    private static final int WIDTH = 20, HEIGHT = 12;

    static void report() {
        final MixedShaders s = new MixedShaders();
        if ("0".equals(System.getenv("AXRB_DIRECT_BLEND"))) {
            s.part("without modes", () -> s.colour("the colour of the paint", 0xff123456, s.drawn((c, p) -> {
                p.setColor(0xff123456);
                p.setShader(new ComposeShader(plain(RED), plain(GREEN), PorterDuff.Mode.SRC_OVER));
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
            }).getPixel(5, 5)));
        } else {
            s.modes();
            s.places();
            s.edges();
            s.calls();
        }
        s.decal();
        s.report("mixed_shaders");
    }

    private interface Draw {
        void on(Canvas canvas, Paint paint);
    }

    private Bitmap drawn(Draw draw) {
        final Bitmap to = Bitmap.createBitmap(WIDTH, HEIGHT, Bitmap.Config.ARGB_8888);
        to.eraseColor(BACK);
        draw.on(new Canvas(to), new Paint());
        return to;
    }

    private static Shader plain(int color) {
        return new LinearGradient(0, 0, 1, 0, color, color, Shader.TileMode.CLAMP);
    }

    /** One colour up to x, and another from there. */
    private static Shader halves(float x, int left, int right) {
        return new LinearGradient(0, 0, 2 * x, 0, new int[] {left, left, right, right}, new float[] {0, .5f, .5f, 1}, Shader.TileMode.CLAMP);
    }

    private static int over(double[] premultiplied, int back) {
        final double[] d = ColorFilters.premultiplied(back);
        int out = 0xff;
        for (int k = 0; k < 3; k++) out = out << 8 | (int) Math.round((premultiplied[k] + d[k] * (1 - premultiplied[3])) * 255);
        return out;
    }

    private void modes() {
        final int below = 0xff30c060, above = 0x9920e0a0;
        for (int[] pair : new int[][] {{below, above}, {above, below}}) {
            final double[] d = ColorFilters.premultiplied(pair[0]), s = ColorFilters.premultiplied(pair[1]);
            for (PorterDuff.Mode mode : PorterDuff.Mode.values()) {
                final String name = Xfermodes.name(mode);
                part(name, () -> {
                    final int expected = over(ColorFilters.blend(name, s, d), BACK);
                    for (int how = 0; how < 3; how++) {
                        final Shader a = plain(pair[0]), b = plain(pair[1]);
                        final Shader shader = how == 0 ? new ComposeShader(a, b, mode) : how == 1 ? new ComposeShader(a, b, new PorterDuffXfermode(mode))
                                : new ComposeShader(a, b, BlendMode.valueOf(name));
                        near("made in way " + how, expected, drawn((c, p) -> {
                            p.setShader(shader);
                            c.drawRect(0, 0, WIDTH, HEIGHT, p);
                        }).getPixel(9, 7));
                    }
                });
            }
        }
        part("DIFFERENCE", () -> near("", over(ColorFilters.blend("DIFFERENCE", ColorFilters.premultiplied(above), ColorFilters.premultiplied(below)), BACK),
                drawn((c, p) -> {
                    p.setShader(new ComposeShader(plain(below), plain(above), BlendMode.DIFFERENCE));
                    c.drawPaint(p);
                }).getPixel(3, 3)));
    }

    /** Each shader has its place: red up to x = 6, or the part of a green one from x = 10. */
    private void places() {
        final Shader left = halves(6, RED, 0), right = halves(10, 0, GREEN);
        part("places", () -> {
            final Shader both = new ComposeShader(left, right, PorterDuff.Mode.SRC_OVER);
            strip("as they are", 0, 6, 10, WIDTH, drawn((c, p) -> {
                p.setShader(both);
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
            }));
            strip("in a moved canvas with a clip", 3, 8, 12, 17, drawn((c, p) -> {
                p.setShader(both);
                c.clipRect(3, 0, 17, HEIGHT);
                c.translate(2, 1);
                c.drawRect(-2, -1, WIDTH, HEIGHT, p);
            }));
            strip("scaled", 0, 3, 5, WIDTH, drawn((c, p) -> {
                p.setShader(both);
                c.scale(.5f, 3);
                c.drawRect(0, 0, 2 * WIDTH, HEIGHT, p);
            }));
            strip("in a layer", 4, 6, 10, 18, drawn((c, p) -> {
                p.setShader(both);
                c.saveLayer(4, 0, 18, HEIGHT, null);
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
                c.restore();
            }));
            final Matrix moved = new Matrix();
            moved.setTranslate(3, 0);
            both.setLocalMatrix(moved);
            strip("with a matrix", 0, 9, 13, WIDTH, drawn((c, p) -> {
                p.setShader(both);
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
            }));
            strip("within another", 0, 9, 13, WIDTH, drawn((c, p) -> {
                p.setShader(new ComposeShader(plain(0), both, PorterDuff.Mode.SRC_OVER));
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
            }));
        });
        part("a turned canvas", () -> {
            final Bitmap to = drawn((c, p) -> {
                p.setShader(new ComposeShader(left, right, PorterDuff.Mode.SRC_OVER));
                c.rotate(90);
                c.drawRect(0, -WIDTH, HEIGHT, 0, p);
            });
            for (int y = 0; y < HEIGHT; y++) near("row " + y, y < 6 ? RED : y < 10 ? BACK : GREEN, to.getPixel(5, y));
        });
        part("a canvas without room", () -> {
            final Bitmap to = drawn((c, p) -> {
                p.setShader(new ComposeShader(left, right, PorterDuff.Mode.SRC_OVER));
                c.scale(0, 1);
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
            });
            colour("nothing", BACK, to.getPixel(5, 5));
        });
    }

    /** The first pixels of a shape have another colour than those within: its picture must not begin or end too early. */
    private void edges() {
        final Shader rows = new LinearGradient(0, 0, 0, 8, new int[] {0, 0, GREEN, GREEN}, new float[] {0, .5f, .5f, 1}, Shader.TileMode.CLAMP);
        final Draw[] calls = {(c, p) -> c.drawRect(4, 3, 16, 9, p), (c, p) -> {
            p.setStrokeWidth(6);
            c.drawLine(4, 6, 16, 6, p);
        }, (c, p) -> {
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(4);
            c.drawOval(6, 5, 14, 20, p);
        }};
        for (int i = 0; i < calls.length; i++) {
            final int call = i;
            part("edges of " + call, () -> {
                final Draw draw = (c, p) -> {
                    p.setShader(new ComposeShader(plain(RED), rows, PorterDuff.Mode.SRC_OVER));
                    c.clipRect(0, 2, WIDTH, HEIGHT);
                    calls[call].on(c, p);
                };
                near("above", RED, drawn(draw).getPixel(9, 3));
                near("below", GREEN, drawn(draw).getPixel(9, 4));
            });
        }
        part("edges at the side", () -> {
            final Shader both = new ComposeShader(plain(RED), halves(5, 0, GREEN), PorterDuff.Mode.SRC_OVER);
            strip("a rectangle", 4, 5, 5, 16, drawn((c, p) -> {
                p.setShader(both);
                c.drawRect(4, 3, 16, 9, p);
            }));
            final Bitmap to = drawn((c, p) -> {
                final Path path = new Path();
                path.addRect(12, 4, 16, 8, Path.Direction.CW);
                path.setFillType(Path.FillType.INVERSE_WINDING);
                p.setShader(both);
                c.drawPath(path, p);
            });
            for (int x = 0; x < WIDTH; x++) near("all but a path at " + x, x < 5 ? RED : x < 12 || x >= 16 ? GREEN : BACK, to.getPixel(x, 6));
        });
    }

    /** Red in [from, red), green in [green, to), and what was there elsewhere. */
    private void strip(String what, int from, int red, int green, int to, Bitmap got) {
        for (int x = 0; x < WIDTH; x++) {
            near(what + " at " + x, x >= from && x < red ? RED : x >= green && x < to ? GREEN : BACK, got.getPixel(x, 6));
        }
    }

    private void calls() {
        final Shader both = new ComposeShader(plain(RED), halves(10, 0, GREEN), PorterDuff.Mode.SRC_OVER);
        final Draw[] calls = {(c, p) -> c.drawRect(2, 2, 18, 10, p), (c, p) -> c.drawRoundRect(2, 2, 18, 10, 3, 3, p), (c, p) -> c.drawOval(2, 2, 18, 10, p),
                (c, p) -> c.drawArc(2, 2, 18, 10, 0, 359, true, p), (c, p) -> c.drawPath(rectangle(), p), (c, p) -> {
                    p.setStrokeWidth(8);
                    c.drawLine(2, 6, 18, 6, p);
                }, (c, p) -> {
                    p.setTextSize(40);
                    c.drawText("\u2588", -4, 24, p);
                }};
        for (int i = 0; i < calls.length; i++) {
            final int call = i;
            part("call " + call, () -> {
                final Bitmap to = drawn((c, p) -> {
                    p.setShader(both);
                    p.setColor(0xff123456);  // only its alpha counts
                    c.clipRect(1, 1, 19, 11);
                    calls[call].on(c, p);
                });
                near("left", RED, to.getPixel(6, 6));
                near("right", GREEN, to.getPixel(13, 6));
                if (call < 6) colour("outside", BACK, to.getPixel(1, 1));
            });
        }
        part("the paint", () -> {
            near("its alpha", 0xff903060, drawn((c, p) -> {
                p.setShader(both);
                p.setAlpha(128);
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
            }).getPixel(5, 5));
            near("its filter", 0xffffff00, drawn((c, p) -> {
                p.setShader(both);
                p.setColorFilter(new PorterDuffColorFilter(RED, PorterDuff.Mode.ADD));
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
            }).getPixel(15, 5));
            near("its mode", 0xff20ffc0, drawn((c, p) -> {
                p.setShader(both);
                p.setXfermode(new PorterDuffXfermode(PorterDuff.Mode.ADD));
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
            }).getPixel(15, 5));
        });
    }

    private static Path rectangle() {
        final Path path = new Path();
        path.addRect(new RectF(2, 2, 18, 10), Path.Direction.CW);
        return path;
    }

    private void decal() {
        part("DECAL", () -> {
            final Shader.TileMode decal = Shader.TileMode.valueOf("DECAL");
            same("its place", 3, decal.ordinal());
            for (int stops = 0; stops < 2; stops++) {
                final Shader line = new LinearGradient(4, 0, 14, 0, new int[] {RED, RED, GREEN, GREEN}, stops == 0 ? null : new float[] {0, .5f, .5f, 1}, decal);
                final Bitmap to = drawn((c, p) -> {
                    p.setShader(line);
                    c.drawRect(0, 0, WIDTH, HEIGHT, p);
                });
                strip("a line", 4, 7, 11, 14, to, stops);
            }
            final Bitmap round = drawn((c, p) -> {
                p.setShader(new RadialGradient(10, 6, 5, RED, RED, decal));
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
            });
            for (int x = 0; x < WIDTH; x++) near("a circle at " + x, x >= 5 && x < 15 ? RED : BACK, round.getPixel(x, 6));
            final Bitmap image = Bitmap.createBitmap(3, 2, Bitmap.Config.ARGB_8888);
            image.eraseColor(RED);
            image.setDensity(320);
            for (int way = 0; way < 3; way++) {
                final Shader.TileMode tileX = way == 1 ? Shader.TileMode.REPEAT : decal, tileY = way == 2 ? Shader.TileMode.MIRROR : decal;
                final Matrix matrix = new Matrix();
                matrix.setTranslate(5, 4);
                final Shader shader = new BitmapShader(image, tileX, tileY);
                shader.setLocalMatrix(matrix);
                final Bitmap to = drawn((c, p) -> {
                    p.setShader(shader);
                    c.drawRect(0, 0, WIDTH, HEIGHT, p);
                });
                for (int y = 0; y < HEIGHT; y++) {
                    for (int x = 0; x < WIDTH; x++) {
                        final boolean in = (way == 1 || x >= 5 && x < 8) && (way == 2 || y >= 4 && y < 6);
                        near("a picture " + way + " at " + x + "," + y, in ? RED : BACK, to.getPixel(x, y));
                    }
                }
            }
            final Bitmap mask = Bitmap.createBitmap(2, 1, Bitmap.Config.ALPHA_8);
            mask.eraseColor(0xff000000);
            final BitmapShader large = new BitmapShader(mask, decal, decal);
            large.setFilterMode(BitmapShader.FILTER_MODE_NEAREST);
            final Matrix scale = new Matrix();
            scale.setScale(4, 8);
            large.setLocalMatrix(scale);
            final Bitmap to = drawn((c, p) -> {
                p.setShader(large);
                p.setColor(GREEN);
                c.drawRect(0, 0, WIDTH, HEIGHT, p);
            });
            strip("a mask", 0, 0, 0, 8, to);
            near("below the mask", BACK, to.getPixel(4, 9));
        });
    }

    private void strip(String what, int from, int red, int green, int to, Bitmap got, int stops) {
        for (int x = 0; x < WIDTH; x++) {
            if (x >= red && x < green && stops == 0) continue;  // red becomes green there
            final int middle = x < 9 ? RED : GREEN;
            near(what + " at " + x + " in way " + stops, x >= from && x < to ? middle : BACK, got.getPixel(x, 6));
        }
    }
}

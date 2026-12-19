package com.zona.bo1vk;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.*;
import java.util.ArrayList;

/** Independent touch bounds for each HUD action. Positions are normalized screen centers. */
final class HudLayout extends FrameLayout {
    private final SharedPreferences prefs;
    private final ArrayList<Item> items = new ArrayList<>();
    private final Editor editor;
    private int screenWidth, screenHeight;
    private boolean noclip;
    private float opacity = 1;
    private Runnable finish;

    HudLayout(Context context) {
        super(context);
        prefs = context.getSharedPreferences("hud_layout", Context.MODE_PRIVATE);
        editor = new Editor(context);
        setMotionEventSplittingEnabled(true);
    }

    private int dp(int n) { return Math.round(n * getResources().getDisplayMetrics().density); }
    private static int clamp(int n, int max) { return Math.max(0, Math.min(n, max)); }

    private final class Item {
        final Button view;
        final String id;
        final int column, row;
        final boolean header, fly;
        int percent, x, y, width, height;
        boolean hidden;
        float cx, cy;

        Item(Button view, String id, int column, int row) {
            this.view = view;
            this.id = id;
            this.column = column;
            this.row = row;
            header = id.equals("pausa") || id.equals("score");
            fly = id.equals("up") || id.equals("down");
            percent = prefs.getInt(id+".size", 100);
            hidden = prefs.getBoolean(id+".hidden", false);
            cx = prefs.getFloat(id+".x", -1);
            cy = prefs.getFloat(id+".y", -1);
        }

        void place() {
            int w = screenWidth, h = screenHeight;
            if (w == 0 || h == 0) return;
            int unit = dp(64);
            int baseH = header ? dp(36) : unit;
            int baseW = header ? baseH * (column == 0 ? 5 : 10) / 3 : unit;
            int left = header ? 18 + column * (baseH * 5 / 3 + 8)
                              : w - 44 - unit - column * (unit + 8);
            int top = header ? 14 : h - 26 - unit - row * (unit + 10);
            width = Math.min(w, baseW * percent / 100);
            height = Math.min(h, baseH * percent / 100);
            x = clamp((cx < 0 ? left + baseW/2 : Math.round(cx*w)) - width/2, w-width);
            y = clamp((cy < 0 ? top + baseH/2 : Math.round(cy*h)) - height/2, h-height);
            LayoutParams lp = new LayoutParams(width, height, Gravity.LEFT | Gravity.TOP);
            lp.leftMargin = x;
            lp.topMargin = y;
            view.setLayoutParams(lp);
        }

        void save(SharedPreferences.Editor e) {
            e.putBoolean(id+".hidden", hidden);
            e.putInt(id+".size", percent).putFloat(id+".x", cx).putFloat(id+".y", cy);
        }
    }

    void addControl(Button button, String id, int column, int row) {
        items.add(new Item(button, id, column, row));
        addView(button, new LayoutParams(1,1));
    }

    @Override protected void onMeasure(int widthSpec, int heightSpec) {
        int w = MeasureSpec.getSize(widthSpec), h = MeasureSpec.getSize(heightSpec);
        if (screenWidth != w || screenHeight != h) {
            screenWidth = w;
            screenHeight = h;
            for (Item item : items) item.place();
        }
        super.onMeasure(widthSpec, heightSpec);
    }

    void display(boolean fly, float alpha) {
        noclip = fly;
        opacity = alpha;
        for (Item item : items) {
            boolean available = item.header || item.fly == fly;
            item.view.setVisibility(available && (editing() || !item.hidden) ? VISIBLE : GONE);
            float gameAlpha = item.header ? 1f : alpha;
            item.view.setAlpha(editing() ? (item.hidden ? 0.8f : 1f) : gameAlpha);
        }
    }

    boolean editing() { return finish != null; }

    void edit(Runnable done) {
        finish = done;
        editor.select(null);
        editor.all.setChecked(false);
        editor.lastTap = null;
        addView(editor, new LayoutParams(-1,-1));
        display(noclip, opacity);
    }

    void done() {
        if (!editing()) return;
        save();
        Runnable callback = finish;
        finish = null;
        removeView(editor);
        display(noclip, opacity);
        callback.run();
    }

    private void save() {
        SharedPreferences.Editor e = prefs.edit();
        for (Item item : items) item.save(e);
        e.apply();
    }

    private final class Editor extends FrameLayout {
        final Paint outline = new Paint(Paint.ANTI_ALIAS_FLAG);
        final LinearLayout bar;
        final TextView label;
        final SeekBar size;
        final CheckBox all, hide;
        final int slop;
        Item selected, lastTap;
        float downX, downY;
        int startX, startY;
        long tapTime;
        boolean dragged;

        Editor(Context c) {
            super(c);
            slop = ViewConfiguration.get(c).getScaledTouchSlop();
            setMotionEventSplittingEnabled(false);
            setBackgroundColor(0x33000000);
            outline.setStyle(Paint.Style.STROKE);
            outline.setStrokeWidth(dp(2));
            outline.setColor(0xff70f5db);
            bar = new LinearLayout(c);
            bar.setGravity(Gravity.CENTER_VERTICAL);
            bar.setBackgroundColor(0xee171d25);
            bar.setPadding(dp(8),0,dp(8),0);
            label = new TextView(c);
            label.setTextColor(0xffffffff);
            label.setTextSize(13);
            bar.addView(label);
            size = new SeekBar(c);
            size.setMin(50);
            size.setMax(200);
            bar.addView(size, new LinearLayout.LayoutParams(dp(150),-2));
            all = new CheckBox(c);
            all.setText("Todos");
            all.setTextColor(0xffffffff);
            bar.addView(all);
            hide = new CheckBox(c);
            hide.setText("Ocultar");
            hide.setTextColor(0xffffffff);
            hide.setOnClickListener(v -> {
                if (selected == null) return;
                selected.hidden = hide.isChecked();
                display(noclip, opacity);
                save();
            });
            bar.addView(hide);
            Button done = new Button(c);
            done.setText("Listo");
            done.setOnClickListener(v -> HudLayout.this.done());
            bar.addView(done);
            addView(bar, new LayoutParams(-2,-2,Gravity.TOP | Gravity.CENTER_HORIZONTAL));
            all.setOnCheckedChangeListener((v,checked) -> {
                if (checked && selected != null && !selected.header) {
                    resize(selected.percent);
                    save();
                }
            });
            size.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                public void onProgressChanged(SeekBar b,int value,boolean user) {
                    if (user && selected != null) resize(value);
                }
                public void onStartTrackingTouch(SeekBar b) {}
                public void onStopTrackingTouch(SeekBar b) { save(); }
            });
        }

        void resize(int value) {
            for (Item item : items) {
                if (item == selected || (all.isChecked() && !selected.header && !item.header)) {
                    item.percent = value;
                    item.place();
                }
            }
            label.setText(value+"%");
            invalidate();
        }

        void select(Item item) {
            selected = item;
            // A blank tap moves the toolbar out of the way of top-edge controls.
            LayoutParams lp = (LayoutParams)bar.getLayoutParams();
            lp.gravity = (item == null ? Gravity.BOTTOM : Gravity.TOP) | Gravity.CENTER_HORIZONTAL;
            bar.setLayoutParams(lp);
            label.setText(item == null ? "Arrastra o toca dos veces para restablecer   " : item.percent+"%");
            size.setVisibility(item == null ? GONE : VISIBLE);
            all.setVisibility(item == null || item.header ? GONE : VISIBLE);
            hide.setVisibility(item == null ? GONE : VISIBLE);
            hide.setChecked(item != null && item.hidden);
            if (item != null) size.setProgress(item.percent);
            invalidate();
        }

        @Override protected void dispatchDraw(Canvas canvas) {
            if (selected != null) {
                Item s = selected;
                canvas.drawRoundRect(s.x,s.y,s.x+s.width,s.y+s.height,dp(8),dp(8),outline);
            }
            super.dispatchDraw(canvas);
        }

        @Override public boolean onTouchEvent(MotionEvent ev) {
            float x = ev.getX(), y = ev.getY();
            switch (ev.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    downX = x;
                    downY = y;
                    dragged = false;
                    for (int i=items.size()-1; i>=0; --i) {
                        Item item = items.get(i);
                        if (item.view.getVisibility() == VISIBLE && x>=item.x && x<item.x+item.width
                                && y>=item.y && y<item.y+item.height) {
                            select(item);
                            startX = item.x;
                            startY = item.y;
                            return true;
                        }
                    }
                    select(null);
                    lastTap = null;
                    break;
                case MotionEvent.ACTION_MOVE:
                    if (selected == null) break;
                    if (!dragged && Math.hypot(x-downX,y-downY) <= slop) break;
                    dragged = true;
                    lastTap = null;
                    Item s = selected;
                    s.cx = (clamp(startX+Math.round(x-downX),getWidth()-s.width)+s.width/2f)/getWidth();
                    s.cy = (clamp(startY+Math.round(y-downY),getHeight()-s.height)+s.height/2f)/getHeight();
                    s.place();
                    bar.setVisibility(INVISIBLE);
                    invalidate();
                    break;
                case MotionEvent.ACTION_UP:
                    bar.setVisibility(VISIBLE);
                    if (selected == null) break;
                    if (dragged) {
                        save();
                    } else if (lastTap == selected && ev.getEventTime()-tapTime <= ViewConfiguration.getDoubleTapTimeout()) {
                        selected.cx = selected.cy = -1;
                        selected.percent = 100;
                        selected.hidden = false;
                        display(noclip, opacity);
                        selected.place();
                        select(selected);
                        lastTap = null;
                        save();
                    } else {
                        lastTap = selected;
                        tapTime = ev.getEventTime();
                    }
                    break;
                case MotionEvent.ACTION_CANCEL:
                    bar.setVisibility(VISIBLE);
                    lastTap = null;
                    save();
                    break;
            }
            return true;
        }
    }
}

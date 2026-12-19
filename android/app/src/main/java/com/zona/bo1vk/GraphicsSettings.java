package com.zona.bo1vk;

import android.app.Activity;
import android.app.Dialog;
import android.content.SharedPreferences;
import android.graphics.Typeface;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.widget.*;
import java.util.Arrays;
import java.util.function.Consumer;

/** Draft changes stay local until Apply. The option order matches GraphicsOptions in Vulkan. */
final class GraphicsSettings {
    private static final String[] PROFILES = {"Ultra", "Balanced", "Performance", "Potato"};
    private static final String[] TABS = {"General", "HUD", "Pantalla", "Materiales", "Iluminación", "Bloom", "Color", "Diagnóstico", "Dev"};
    private static final int[] START = {0,5,9,15,19,25,27};
    private static final String[] NOTES = {
        "La resolución afecta a la escena 3D. El HUD conserva la resolución de pantalla.",
        "Pon los reflejos a cero para omitir la lectura del mapa de entorno.",
        "La luz precalculada afecta al escenario. La luz ambiente afecta a personajes y objetos.",
        "Bloom a cero desactiva los tres pases y los rayos. Un umbral alto limita el halo a los focos intensos.",
        "VisionSet usa el ajuste de color del mapa. La nitidez añade cuatro lecturas por píxel.",
        "Las vistas aíslan componentes de la escena. Bloom requiere intensidad mayor que cero. Selecciona Final para jugar."
    };
    private static final class Option {
        final String key, title;
        final int min, max, step;
        final String[] labels;
        Option(String key, String title, int min, int max, int step, String... labels) {
            this.key=key; this.title=title; this.min=min; this.max=max; this.step=step;
            this.labels=labels;
        }
        String format(int v) {
            if (labels.length>0) return labels[v];
            if (max==1) return v==0 ? "No" : "Sí";
            if (key.equals("Fov")) return v+"°";
            return v+(key.equals("Lights") ? "" : "%");
        }
    }
    private static final Option[] OPTIONS = {
        new Option("Scale", "Resolución interna", 35, 100, 5),
        new Option("Lights", "Luces dinámicas", 0, 12, 1),
        new Option("FrameCap", "Límite de FPS", 0, 4, 1, "Libre", "30", "45", "60", "90"),
        new Option("Fov", "Campo vertical", 45, 90, 1),
        new Option("Particles", "Partículas", 0, 1, 1),
        new Option("Normal", "Mapas de normales", 0, 1, 1),
        new Option("Specular", "Brillo especular", 0, 150, 5),
        new Option("Reflection", "Reflejos del entorno", 0, 150, 5),
        new Option("Scroll", "Efectos del portal", 0, 1, 1),
        new Option("Baked", "Luz precalculada", 25, 180, 5),
        new Option("Models", "Luz ambiente en modelos", 30, 220, 5),
        new Option("Direct", "Intensidad de luces", 0, 200, 5),
        new Option("Sky", "Luz exterior", 0, 200, 5),
        new Option("Emissive", "Materiales luminosos", 0, 200, 5),
        new Option("Fog", "Densidad de niebla", 0, 250, 5),
        new Option("Bloom", "Intensidad del bloom", 0, 150, 5),
        new Option("Threshold", "Umbral de brillo", 20, 180, 5),
        new Option("Spread", "Radio del halo", 50, 250, 5),
        new Option("Rays", "Rayos de luz", 0, 150, 5),
        new Option("Film", "VisionSet del mapa", 0, 1, 1),
        new Option("Exposure", "Exposición", 40, 200, 5),
        new Option("Saturation", "Saturación", 0, 170, 5),
        new Option("Contrast", "Contraste", 60, 140, 5),
        new Option("Vignette", "Viñeta", 0, 100, 5),
        new Option("Sharp", "Nitidez", 0, 100, 5),
        new Option("Debug", "Vista de diagnóstico", 0, 5, 1, "Final", "Albedo", "Normales", "Iluminación", "Emisión", "Bloom"),
        new Option("Cull", "Descartar fuera de c\u00e1mara", 0, 1, 1),
    };
    private static final int[][] PRESETS = {
        {100, 12, 0, 59, 1, 1, 70, 60, 1, 85, 120, 85, 100, 100, 95, 60, 80, 160, 90, 1, 105, 80, 100, 25, 15, 0, 1},
        {75, 6, 0, 59, 1, 1, 70, 55, 1, 85, 120, 85, 100, 100, 95, 50, 80, 140, 65, 1, 105, 80, 100, 20, 0, 0, 1},
        {60, 3, 0, 59, 1, 1, 45, 0, 1, 85, 125, 95, 85, 100, 90, 0, 80, 125, 0, 1, 105, 80, 100, 10, 0, 0, 1},
        {40, 0, 0, 59, 0, 0, 0, 0, 0, 85, 140, 100, 75, 100, 75, 0, 80, 100, 0, 0, 105, 80, 100, 0, 0, 0, 1},
    };
    private final Activity activity;
    private final SharedPreferences prefs;
    private final Consumer<int[]> apply;
    private int base, tab, savedBase;
    private int[] savedGraphics;
    private View[][] instantPages;
    private LinearLayout profiles, footer;
    private TextView close;
    private int[] draft;
    private LinearLayout rows;
    private ScrollView scroll;
    private TextView status;
    private final TextView[] presets = new TextView[4], tabs = new TextView[TABS.length];

    GraphicsSettings(Activity activity, Consumer<int[]> apply) {
        this.activity = activity;
        this.apply = apply;
        prefs = activity.getPreferences(Activity.MODE_PRIVATE);
    }
    private void read() {
        base = Math.max(0, Math.min(3, prefs.getInt("graphics",1)));
        draft = PRESETS[base].clone();
        for (int i=0;i<draft.length;i++) {
            Option o=OPTIONS[i];
            int v=prefs.getInt("vk."+o.key,draft[i]);
            if (v>=o.min && v<=o.max && (v-o.min)%o.step==0) draft[i]=v;
        }
    }
    void restore() { read(); apply.accept(draft.clone()); }

    private int dp(int n) { return Math.round(n*activity.getResources().getDisplayMetrics().density); }
    private LinearLayout line(boolean vertical) {
        LinearLayout box=new LinearLayout(activity);
        box.setOrientation(vertical ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
        box.setGravity(Gravity.CENTER_VERTICAL);
        return box;
    }
    private TextView label(String s, int size, int color) {
        TextView t=new TextView(activity);
        t.setText(s); t.setTextSize(size); t.setTextColor(color);
        t.setPadding(dp(8),dp(4),dp(8),dp(4));
        return t;
    }
    private TextView button(String text, Runnable action) {
        TextView t=label(text,13,0xfff4f2ee);
        t.setTypeface(Typeface.DEFAULT_BOLD);
        t.setGravity(Gravity.CENTER);
        t.setMinHeight(dp(39)); t.setFocusable(true);
        t.setBackgroundColor(0xff282c32);
        t.setOnClickListener(v -> action.run());
        t.setOnFocusChangeListener((v, focused) -> v.setAlpha(focused ? 0.7f : 1f));
        return t;
    }
    private void flex(LinearLayout box, View view, float weight) {
        LinearLayout.LayoutParams p=new LinearLayout.LayoutParams(0,-2,weight);
        p.setMargins(dp(1),dp(1),dp(1),dp(1));
        box.addView(view,p);
    }
    private void refresh() {
        boolean custom=!Arrays.equals(draft,PRESETS[base]);
        status.setText((custom ? "Personalizado" : PROFILES[base])+"  ·  "+draft[0]+"%  ·  "+draft[1]+" luces");
        for (int i=0;i<presets.length;i++)
            presets[i].setBackgroundColor(i==base ? 0xff96312b : 0xff282c32);
        for (int i=0;i<tabs.length;i++)
            tabs[i].setBackgroundColor(i==tab ? 0xff5b322e : 0xff191c20);
    }
    private void render() {
        rows.removeAllViews();
        boolean instant = instantPages[tab] != null;
        profiles.setVisibility(instant ? View.GONE : View.VISIBLE);
        status.setVisibility(instant ? View.GONE : View.VISIBLE);
        boolean showClose = instant && savedBase == base && Arrays.equals(savedGraphics, draft);
        footer.setVisibility(showClose ? View.GONE : View.VISIBLE);
        close.setVisibility(showClose ? View.VISIBLE : View.GONE);
        if (instant) {
            for (View control : instantPages[tab]) {
                rows.addView(control, -1, -2);
            }
            rows.addView(label("Los cambios de esta pestaña se aplican al instante.",12,0xffb6bcc3));
            refresh();
            return;
        }
        int section = tab - 2;
        for (int i=START[section];i<START[section+1];i++) {
            final int index=i;
            Option o=OPTIONS[i];
            LinearLayout row=line(false);
            row.setMinimumHeight(dp(46));
            row.setBackgroundColor(i%2==0 ? 0xff202329 : 0xff191c20);
            flex(row,label(o.title,14,0xffecece8),1.25f);
            if (o.labels.length>0 || o.max==1) {
                TextView choice=button(o.format(draft[i]),() -> {
                    draft[index]=(draft[index]+1)%(o.max+1);
                    render();
                });
                flex(row,choice,1);
            } else {
                TextView value=label(o.format(draft[i]),14,0xffffbb8c);
                value.setGravity(Gravity.END);
                SeekBar bar=new SeekBar(activity);
                bar.setMax((o.max-o.min)/o.step);
                bar.setProgress((draft[i]-o.min)/o.step);
                bar.setProgressTintList(android.content.res.ColorStateList.valueOf(0xffdb654c));
                bar.setThumbTintList(android.content.res.ColorStateList.valueOf(0xffffbc99));
                bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                    public void onStartTrackingTouch(SeekBar b) {}
                    public void onStopTrackingTouch(SeekBar b) {}
                    public void onProgressChanged(SeekBar b,int progress,boolean user) {
                        draft[index]=o.min+progress*o.step;
                        value.setText(o.format(draft[index]));
                        refresh();
                    }
                });
                flex(row,bar,1.5f);
                row.addView(value,dp(72),-2);
            }
            rows.addView(row);
        }
        rows.addView(label(NOTES[section],12,0xffb6bcc3));
        refresh();
    }
    private Dialog activeDialog;

    void preview(Consumer<Runnable> open) {
        Dialog dialog = activeDialog;
        if (dialog == null) return;
        dialog.hide();
        open.accept(dialog::show);
    }

    void show(View[] general, View[] hud, View[] dev, Consumer<Runnable> edit) {
        instantPages = new View[TABS.length][];
        instantPages[0] = general;
        instantPages[1] = hud;
        instantPages[TABS.length-1] = dev;
        tab = 0;
        read();
        savedBase = base;
        savedGraphics = draft.clone();
        Dialog dialog=new Dialog(activity,android.R.style.Theme_Material_NoActionBar_Fullscreen);
        activeDialog = dialog;
        hud[2].setOnClickListener(v -> preview(edit));
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        LinearLayout panel=line(true);
        panel.setBackgroundColor(0xff101215);
        panel.setPadding(dp(16),dp(6),dp(16),dp(6));
        LinearLayout header=line(false);
        flex(header,label("AJUSTES",18,0xfffaf6ef),1);
        status=label("",13,0xffffbc99);
        header.addView(status);
        panel.addView(header);
        profiles=line(false);
        for (int i=0;i<4;i++) {
            final int id=i;
            presets[i]=button(PROFILES[i],() -> { base=id; draft=PRESETS[id].clone(); render(); });
            flex(profiles,presets[i],1);
        }
        panel.addView(profiles);
        LinearLayout middle=line(false);
        ScrollView menu=new ScrollView(activity);
        LinearLayout categories=line(true);
        for(int i=0;i<TABS.length;i++) {
            final int id=i;
            tabs[i]=button(TABS[i],() -> { tab=id; render(); scroll.scrollTo(0,0); });
            categories.addView(tabs[i],-1,-2);
        }
        menu.addView(categories);
        middle.addView(menu,dp(136),-1);
        scroll=new ScrollView(activity);
        rows=line(true);
        scroll.addView(rows);
        middle.addView(scroll,new LinearLayout.LayoutParams(0,-1,1));
        panel.addView(middle,new LinearLayout.LayoutParams(-1,0,1));
        footer=line(false);
        flex(footer,button("Cancelar",dialog::dismiss),1);
        flex(footer,button("Restablecer perfil",() -> { draft=PRESETS[base].clone(); render(); }),1.4f);
        TextView save=button("Aplicar",() -> {
            SharedPreferences.Editor e=prefs.edit().putInt("graphics",base);
            for(int i=0;i<draft.length;i++) e.putInt("vk."+OPTIONS[i].key,draft[i]);
            apply.accept(draft.clone());
            e.apply();
            dialog.dismiss();
        });
        save.setBackgroundColor(0xffa8332a);
        flex(footer,save,1);
        panel.addView(footer);
        close=button("Volver",dialog::dismiss);
        panel.addView(close,-1,-2);
        LinearLayout content = rows;
        dialog.setOnDismissListener(d -> {
            content.removeAllViews();
            if (activeDialog == dialog) activeDialog = null;
        });
        dialog.setContentView(panel);
        render();
        dialog.show();
        Window w=dialog.getWindow();
        w.setLayout(-1,-1);
        w.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN |
            View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
    }
}

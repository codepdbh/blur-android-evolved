package com.androidevolved.blur;

import android.app.ActivityManager;
import android.content.Context;
import android.content.SharedPreferences;

/**
 * Launcher options. GameActivity reads them when the game process starts and hands them to the native
 * runtime before the guest boots; changing one takes effect on the next JUGAR.
 */
final class GameOptions {
    static final class Option {
        final String key, title, defaultValue;
        final String[] values, labels;
        Option(String key, String title, String defaultValue, String[] values, String[] labels) {
            this.key = key; this.title = title; this.defaultValue = defaultValue; this.values = values; this.labels = labels;
        }
        String label(String value) {
            for (int i = 0; i < values.length; i++) if (values[i].equals(value)) return labels[i];
            return value;
        }
    }

    static final String RESOLUTION = "resolution", FPS = "fps", WIDESCREEN = "widescreen", LATENCY = "latency",
            TEXTURES = "textures", MINIMAP = "minimap", LANGUAGE = "language", GAMEPAD = "gamepad",
            ONLINE_LOGIN = "online_login", TEXTURE_DETAIL = "texture_detail", GRAPHICS = "graphics_detail";

    static final Option[] ALL = {
            new Option(RESOLUTION, "Resolución interna", "auto",
                    new String[] {"auto", "100", "75", "50", "720", "540", "480", "360", "300", "240"},
                    new String[] {"Automático · según el teléfono", "Nativa · máxima calidad", "75% · equilibrada", "50% · rendimiento",
                            "720p · adaptada a la pantalla", "540p · equilibrada", "480p · rendimiento", "360p · alto rendimiento",
                            "300p · muy alto rendimiento", "240p · máximo rendimiento"}),
            new Option(FPS, "Límite de FPS", "60",
                    new String[] {"30", "60", "90", "120", "0"},
                    new String[] {"30 FPS · ahorra batería", "60 FPS", "90 FPS", "120 FPS", "Sin límite"}),
            new Option(WIDESCREEN, "Pantalla panorámica", "on",
                    new String[] {"on", "off"},
                    new String[] {"HUD proporcional", "HUD original estirado"}),
            new Option(MINIMAP, "Minimapa", "top",
                    new String[] {"top", "bottom"},
                    new String[] {"Arriba a la izquierda", "Abajo a la izquierda (original)"}),
            new Option(LATENCY, "Sincronía CPU/GPU", "2",
                    new String[] {"2", "1"},
                    new String[] {"Rendimiento · CPU y GPU en paralelo", "Baja latencia · menos FPS"}),
            new Option(TEXTURES, "Texturas comprimidas", "auto",
                    new String[] {"auto", "cpu"},
                    new String[] {"Automático · GPU si las soporta", "Convertir en CPU · compatibilidad"}),
            new Option(GRAPHICS, "Calidad gráfica", "auto",
                    new String[] {"auto", "game", "1", "2", "3", "4"},
                    new String[] {"Automático · según el teléfono", "La del menú de opciones del juego", "Baja · máximo rendimiento",
                            "Media · la original del juego", "Alta", "Muy alta · máxima calidad"}),
            new Option(TEXTURE_DETAIL, "Detalle de texturas", "auto",
                    new String[] {"auto", "full", "half", "quarter"},
                    new String[] {"Automático · según la memoria", "Completo · original",
                            "Medio · ¼ de memoria de vídeo", "Bajo · máximo ahorro de memoria"}),
            new Option(GAMEPAD, "Mando Bluetooth/USB", "keys",
                    new String[] {"keys", "directinput"},
                    new String[] {"Como teclado · compatible", "Joystick DirectInput · analógico, experimental"}),
            new Option(ONLINE_LOGIN, "Inicio de sesión online", "skip",
                    new String[] {"skip", "show"},
                    new String[] {"Omitir · servidores de Blur cerrados", "Mostrar al iniciar"}),
    };

    private static final String PREFS = "blur_game";

    private GameOptions() {}

    static SharedPreferences prefs(Context context) {
        return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    static Option find(String key) {
        for (Option o : ALL) if (o.key.equals(key)) return o;
        throw new IllegalArgumentException(key);
    }

    static String get(Context context, String key) {
        Option o = find(key);
        String value = prefs(context).getString(key, o.defaultValue);
        for (String allowed : o.values) if (allowed.equals(value)) return value;
        return o.defaultValue;
    }

    static void set(Context context, String key, String value) {
        prefs(context).edit().putString(key, value).apply();
    }

    /**
     * Largest texture levels the GPU leaves out (0-2) for textures decoded on the CPU. Decoded DXT
     * textures take four times the memory of the PC's: on a 3.7 GB Redmi Note 8 a race left 94 MB
     * available and the game's memory in swap. Automatic leaves one level out below 6 GB of RAM.
     */
    static int textureLevelSkip(Context context) {
        switch (get(context, TEXTURE_DETAIL)) {
            case "full": return 0;
            case "half": return 1;
            case "quarter": return 2;
            default:
                long total = totalMemory(context);
                return total > 0 && total < 6L * 1024 * 1024 * 1024 ? 1 : 0;
        }
    }

    /**
     * The game's own graphical detail (1-4, settings.xml) to apply at start, or 0 to keep what its
     * options menu saved. Detail 1 drops the lighting prepass and the costly post effects: on the
     * Redmi Note 8 (Adreno 610) races went from 12-13 to 15-18 FPS. Automatic picks it for weak GPUs
     * and small memories and leaves stronger phones as the game has them.
     */
    static int graphicalDetail(Context context) {
        String value = get(context, GRAPHICS);
        if (value.equals("game")) return 0;
        if (!value.equals("auto")) return Integer.parseInt(value);
        long total = totalMemory(context);
        return weakGpu() || (total > 0 && total < 9L * 1024 * 1024 * 1024 / 2) ? 1 : 0;
    }

    static final String ONLINE_SERVER = "online_server", DEFAULT_ONLINE_SERVER = "eahub.eu";

    /** EA Nation replacement server: the game's *.ea.com hosts resolve to this name or IPv4 address. */
    static String onlineServer(Context context) {
        String value = prefs(context).getString(ONLINE_SERVER, DEFAULT_ONLINE_SERVER);
        return validServer(value) ? value : DEFAULT_ONLINE_SERVER;
    }

    static boolean validServer(String value) {
        return value != null && value.length() <= 253 && value.matches("[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?(\\.[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?)*");
    }

    /** The game's language folder name (LANGUAGES/<file>.bin) chosen in the launcher. */
    static String language(Context context) {
        return prefs(context).getString(LANGUAGE, "English");
    }

    /** SoCs whose GPU does not keep up at 75% of a 1080p screen (Adreno 610/613, Mali-G52/G57 MC2, PowerVR GE8320...). */
    static final String[] WEAK_GPU_SOCS = {"MT6855", "MT6765", "MT6762", "MT6768", "MT6769", "MT6785",
            "MT6789", "MT6833", "MT6835", "T606", "T612", "T616", "T618", "UMS9230", "SC9863", "SM6225", "SM4350",
            "SM4450", "SM6115", "SM6125", "SM4250", "S5E3830"};

    static boolean weakGpu() {
        if (android.os.Build.VERSION.SDK_INT < 31 || android.os.Build.SOC_MODEL == null) return false;
        String soc = android.os.Build.SOC_MODEL.toUpperCase(java.util.Locale.ROOT);
        for (String model : WEAK_GPU_SOCS) if (soc.contains(model)) return true;
        return false;
    }

    static long totalMemory(Context context) {
        ActivityManager manager = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        if (manager != null) manager.getMemoryInfo(memory);
        return memory.totalMem;
    }

    /**
     * Automatic resolution, by the phone's memory (which follows its class: a 4 GB phone has an
     * Adreno 610, Mali-G52 or PowerVR GE8320 class GPU). On the 3.7 GB Redmi Note 8 the 75% default
     * (1756x810) kept the GPU busy 40-48 ms a frame in the menus and left 50 MB of memory free in a
     * race, where the Adreno driver now and then lost the device.
     */
    static String automaticResolution(Context context) {
        long total = totalMemory(context), gb = 1024L * 1024 * 1024;
        if (weakGpu() || (total > 0 && total < 9 * gb / 2)) return "540";
        if (total <= 0) return "720";
        if (total < 7 * gb) return "720";
        return "1080";
    }

    /** Render size for the selected resolution on a display of width × height (landscape). */
    static int[] renderSize(Context context, int width, int height) {
        String value = get(context, RESOLUTION);
        if (value.equals("auto")) {
            value = automaticResolution(context);
            if (Integer.parseInt(value) >= height) value = "100";
        }
        if (!value.equals("100") && !value.equals("75") && !value.equals("50")) {   // a height in lines
            int renderHeight = Integer.parseInt(value);
            return new int[] {Math.round((width * (float) renderHeight / height) / 2f) * 2, renderHeight};
        }
        float scale = Integer.parseInt(value) / 100f;
        return new int[] {Math.round(width * scale / 2f) * 2, Math.round(height * scale / 2f) * 2};
    }
}

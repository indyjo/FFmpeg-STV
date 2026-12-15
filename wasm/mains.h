/*
 * Prototypes for the renamed tool entry points. The compile lines define
 * main as one of these names, and FFmpeg builds with -Werror=missing-prototypes.
 */
int ffmpeg_main(int argc, char **argv);
int ffprobe_main(int argc, char **argv);
int palopt_main(int argc, char **argv);
void ffprobe_show_help_default(const char *opt, const char *arg);

/*
 * One entry point for the in-browser tools. callMain's argv is either
 * ["ffmpeg", ...] or ["studio", "ffmpeg", ...], depending on the runtime.
 */
#include <string.h>

int ffmpeg_main(int argc, char **argv);
int ffprobe_main(int argc, char **argv);
int palopt_main(int argc, char **argv);

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int is_tool(const char *name)
{
    return !strcmp(name, "ffmpeg") || !strcmp(name, "ffprobe") || !strcmp(name, "stv-palopt");
}

int main(int argc, char **argv)
{
    const char *tool;
    char **args;
    int nargs;

    if (argc < 1)
        return 1;
    tool = base_name(argv[0]);
    args = argv;
    nargs = argc;
    if (!is_tool(tool)) {
        if (argc < 2)
            return 1;
        tool = base_name(argv[1]);
        args = argv + 1;
        nargs = argc - 1;
    }
    if (!strcmp(tool, "ffmpeg"))
        return ffmpeg_main(nargs, args);
    if (!strcmp(tool, "ffprobe"))
        return ffprobe_main(nargs, args);
    if (!strcmp(tool, "stv-palopt"))
        return palopt_main(nargs, args);
    return 1;
}

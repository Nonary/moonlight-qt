#include <dlfcn.h>

int main(int argc, char *argv[])
{
    if (argc != 2)
        return 1;

    void *layer = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!layer)
        return 1;

    int usable = dlsym(layer, "vkNegotiateLoaderLayerInterfaceVersion") != 0;
    dlclose(layer);
    return usable ? 0 : 1;
}

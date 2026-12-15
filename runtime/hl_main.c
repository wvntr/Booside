/* booside-runtime: the runtime is libhotelluigi.so beside this program (boot.c hl_host_main), so the whole of it can be
 * prebuilt. */
int hl_host_main(int argc, char **argv);
int main(int argc, char **argv) { return hl_host_main(argc, argv); }

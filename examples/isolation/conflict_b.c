/* Static lib B: intentionally defines the SAME global symbol as conflict_a.c */
int conflicting_magic_value(void) {
    return 222;
}

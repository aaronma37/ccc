/* Static lib A: intentionally defines the SAME global symbol as conflict_b.c */
int conflicting_magic_value(void) {
    return 111;
}

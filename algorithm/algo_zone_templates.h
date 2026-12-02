/*
 * Change Logs:
 * Date           Author       Notes
 * 2026-12-02                  From two recordings of one right-handed person.
 * 2026-12-02                  Turned into body axes with the samples.
 */
#ifndef ALGO_ZONE_TEMPLATES_H
#define ALGO_ZONE_TEMPLATES_H

/* The attitudes the zones are known by. Only algo_zone.c includes this file.

   One line is one face of one zone as one person brushed it: the zone, the direction of world up
   seen from the body in 1/127, and the heading of the handle in 1/65536 turn. The heading is
   against the facing angle: zero lies midway between the bristle-down and bristle-up faces of the
   left and of the right back teeth, positive is the head of the brush towards the right of the
   user. The comment gives the roll about the handle (0 bristles down, 180 bristles up), the
   elevation of the handle and the heading in degrees, and how long that face was brushed.

   Body axes: X along the handle towards the head, Z where the bristles point. The two recordings
   were made in the axes of the chip, Y towards the head and the bristles on the -Z side; the
   directions below are those plateaus turned into body axes, the same attitudes as before.

   The table is the plateaus of PQK_20261202_030249 and PQK_20261202_032603, both brushed after the
   prompts by the same person, right-handed. The upper front teeth have three lines: the outside
   twice, handle across the mouth, and the inside with the bristles up and the handle about 40
   degrees off. The inside brushed with the handle straight into the mouth is left out on purpose:
   it is the attitude of the chewing surfaces of the upper left and right, and with it in the table
   none of the three can be told apart. Brushed that way, the time goes to the upper left or right. */
static const zone_template_t zone_templates[] = {
    {1, {  56,  -41, -106},  -1667}, /* lower left    -21   26    -9   4.0 s */
    {1, {  64,  -20, -108},   -959}, /* lower left    -11   30    -5   5.3 s */
    {1, {  50,   17, -115},  -1058}, /* lower left      9   23    -6   7.6 s */
    {1, {  58,   28, -110},   -545}, /* lower left     14   27    -3   7.8 s */
    {1, {  54,   41, -107},  -1072}, /* lower left     21   25    -6   3.9 s */
    {1, {  43,   91,  -78},  -1315}, /* lower left     49   20    -7   5.1 s */
    {1, {  50,   90,  -75},   -982}, /* lower left     50   23    -5   7.8 s */
    {2, {  46,  -61, -102},   1060}, /* lower right   -31   21    +6   5.2 s */
    {2, {  42,  -40, -113},   1112}, /* lower right   -20   19    +6   8.0 s */
    {2, {  42,   -9, -119},   1366}, /* lower right    -4   19    +8   2.7 s */
    {2, {  46,   48, -108},   2131}, /* lower right    24   21   +12   6.3 s */
    {2, {  43,   77,  -91},   2536}, /* lower right    40   20   +14   9.2 s */
    {2, {  42,   93,  -75},   3085}, /* lower right    51   19   +17   8.3 s */
    {3, {  31,   -1,  123},  -1438}, /* upper left   -180   14    -8   5.2 s */
    {3, {  46,   -3,  118},  -2049}, /* upper left   -178   21   -11   4.7 s */
    {3, {  62, -111,   -9},  -3037}, /* upper left    -85   29   -17   7.1 s */
    {3, {  69, -100,  -37},  -4024}, /* upper left    -70   33   -22   8.7 s */
    {3, {  38,   57,  107},   -231}, /* upper left    152   18    -1   4.6 s */
    {3, {  40,   20,  119},   -949}, /* upper left    171   18    -5   8.2 s */
    {4, {  37,   -3,  121},   1574}, /* upper right  -178   17    +9   6.3 s */
    {4, {  26,  -17,  123},   1180}, /* upper right  -172   12    +6   3.8 s */
    {4, {  30,  -40,  117},    191}, /* upper right  -161   14    +1   8.9 s */
    {4, {  37,  -53,  109},    247}, /* upper right  -154   17    +1   5.8 s */
    {4, {  54,  115,   -4},   3213}, /* upper right    88   25   +18   6.8 s */
    {4, {  44,  115,   33},   4318}, /* upper right   106   20   +24   3.6 s */
    {4, {  49,   97,   66},   3685}, /* upper right   125   23   +20   2.0 s */
    {5, {  27, -123,   18},  -9740}, /* upper front   -98   12   -54   6.3 s */
    {5, {  42, -120,   -6}, -10990}, /* upper front   -87   19   -60  15.3 s */
    {5, {  25,   29,  121},  -7982}, /* upper front   167   12   -44  10.2 s */
    {6, {  30, -116,  -44},  -9909}, /* lower front   -69   13   -54   3.5 s */
    {6, {  26, -101,  -73},  -9870}, /* lower front   -54   12   -54   8.6 s */
    {6, {  39,  -96,  -74}, -10703}, /* lower front   -52   18   -59  12.2 s */
    {6, {  29,   11, -123},  -8258}, /* lower front     5   13   -45   5.8 s */
    {6, {  27,   46, -115},  -7326}, /* lower front    22   12   -40   8.0 s */
};

#endif /* ALGO_ZONE_TEMPLATES_H */

#include <stdio.h>

int main() {
    char name[32];
    int age;

    printf("What is your name? ");
    scanf("%31s", name);
    printf("How old are you? ");
    if (scanf("%d", &age) != 1) {
        printf("That is not a number.\n");
        return 1;
    }

    printf("Hello %s! In ten years you will be %d.\n", name, age + 10);
    for (int i = 1; i <= 3; i++) printf("%d x %.2f = %.2f\n", i, 1.5, i * 1.5);
    return 0;
}

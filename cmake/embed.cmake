# cmake -DIN=file -DOUT=file.c -DNAME=symbol -P embed.cmake
# writes the file's bytes as a C array (const char NAME[]; const unsigned NAME_size)
file(READ ${IN} hex HEX)
string(LENGTH "${hex}" n)
math(EXPR bytes "${n} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," arr "${hex}")
file(WRITE ${OUT} "/* generated from ${IN} */\nconst char ${NAME}[] = {${arr}0};\nconst unsigned ${NAME}_size = ${bytes};\n")

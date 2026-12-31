# game.cld: бібліотека для 2D-ігор

`use "game.cld"`. Віконні функції працюють лише на Windows. Приклад: `game_demo.cld`.

Числа цілі, кути в градусах, `g_sin`/`g_cos` помножені на 1000. Збирати з папки, де лежать `game.cld` і `stdlib.cld`.

## window and game loop

- `g_open(title, w, h)`
- `g_set_fps(n)`
- `g_quit()`
- `g_event(e)`
- `g_next()`
- `g_width()`
- `g_height()`
- `g_dt()`
- `g_fps()`
- `g_frame()`
- `g_elapsed()`

## keyboard and mouse

- `g_key(k)`
- `g_key_pressed(k)`
- `g_key_released(k)`
- `g_any_key()`
- `g_axis_x()`
- `g_axis_y()`
- `g_mouse_x()`
- `g_mouse_y()`
- `g_mouse_down(b)`
- `g_mouse_pressed(b)`
- `g_mouse_released(b)`
- `g_wheel()`
- `g_mouse_world_x()`
- `g_mouse_world_y()`
- `g_mouse_in(x, y, w, h)`
- `g_hand_cursor(on)`

## colors

- `BLACK()`
- `WHITE()`
- `GRAY()`
- `RED()`
- `GREEN()`
- `BLUE()`
- `YELLOW()`
- `ORANGE()`
- `PURPLE()`
- `g_random_color()`
- `g_gray(v)`
- `g_hsv(h, s, v)`

## drawing (screen coordinates)

- `g_clear(c)`
- `g_rect(x, y, w, h, c)`
- `g_round_rect(x, y, w, h, r, c)`
- `g_rect_alpha(x, y, w, h, c, a)`
- `g_frame_rect(x, y, w, h, c, t)`
- `g_circle(x, y, r, c)`
- `g_circle_alpha(x, y, r, c, a)`
- `g_ring(x, y, r, c, t)`
- `g_line(x1, y1, x2, y2, c, t)`
- `g_triangle(x1, y1, x2, y2, x3, y3, c)`
- `g_polygon(cx, cy, r, sides, angle, c)`
- `g_gradient(x, y, w, h, c1, c2)`
- `g_shadow(x, y, w, h)`
- `g_grid(cell, c)`
- `g_text(x, y, text, size, c)`
- `g_text_center(y, text, size, c)`
- `g_text_width(text, size)`
- `g_bar(x, y, w, h, value, most, c)`
- `g_show_fps()`
- `g_button(x, y, w, h, label)`

## images and animation

- `g_load(path)`
- `g_unload(id)`
- `g_image_width(id)`
- `g_image_height(id)`
- `g_image(id, x, y, w, h)`
- `g_image_alpha(id, x, y, w, h, a)`
- `g_image_center(id, x, y, w, h)`
- `g_tile_background(id, w, h, offset_x)`
- `g_anim(frames, ms)`
- `g_anim_index(an)`
- `g_anim_draw(an, x, y, w, h)`
- `g_anim_restart(an)`
- `g_anim_done(an)`

## sound

- `g_sound(path)`
- `g_beep()`

## math

- `g_mod(a, n)`
- `g_wrap(v, lo, hi)`
- `g_lerp(a, b, percent)`
- `g_remap(v, a, b, c, d)`
- `g_approach(v, goal, step)`
- `g_chance(percent)`
- `g_random_sign()`
- `g_dice(sides)`
- `g_weighted(weights)`
- `g_angle_wrap(a)`
- `g_sin(deg)`
- `g_cos(deg)`
- `g_dir_x(deg, length)`
- `g_dir_y(deg, length)`
- `g_angle(x1, y1, x2, y2)`
- `g_turn(a, goal, step)`
- `g_dist_sq(x1, y1, x2, y2)`
- `g_dist(x1, y1, x2, y2)`
- `g_manhattan(x1, y1, x2, y2)`

## vectors [x, y]

- `g_vec(x, y)`
- `g_vec_add(a, b)`
- `g_vec_sub(a, b)`
- `g_vec_scale(a, k)`
- `g_vec_dot(a, b)`
- `g_vec_len(a)`
- `g_vec_resize(a, length)`

## collisions

- `g_point_in_rect(px, py, x, y, w, h)`
- `g_point_in_circle(px, py, cx, cy, r)`
- `g_rects_hit(x1, y1, w1, h1, x2, y2, w2, h2)`
- `g_circles_hit(x1, y1, r1, x2, y2, r2)`
- `g_circle_rect_hit(cx, cy, r, x, y, w, h)`
- `g_lines_hit(x1, y1, x2, y2, x3, y3, x4, y4)`

## entities (maps: x, y, w, h, vx, vy, alive)

- `g_entity(x, y, w, h)`
- `g_set_velocity(e, vx, vy)`
- `g_move(e)`
- `g_gravity(e, g, max_fall)`
- `g_friction(e, f)`
- `g_jump(e, power)`
- `g_keep_inside(e, w, h)`
- `g_bounce_inside(e, w, h)`
- `g_wrap_around(e, w, h)`
- `g_offscreen(e)`
- `g_hit(a, b)`
- `g_first_hit(e, list)`
- `g_move_solid(e, walls)`
- `g_follow(e, x, y, speed)`
- `g_nearest(x, y, list)`
- `g_remove_dead(list)`
- `g_draw_entity(e, c)`

## camera

- `g_camera(x, y)`
- `g_camera_follow(e, percent)`
- `g_camera_limit(world_w, world_h)`
- `g_shake(power)`
- `g_shake_update()`
- `g_screen_x(x)`
- `g_screen_y(y)`

## particles (a list of maps)

- `g_emit(list, x, y, count, speed, life, c)`
- `g_particles_update(list, gravity)`
- `g_particles_draw(list, size)`
- `g_stars(count)`
- `g_stars_draw(stars, speed)`

## tile grids (map: w, h, cells)

- `g_tilemap(w, h, fill)`
- `g_tile_in(t, x, y)`
- `g_tile(t, x, y)`
- `g_tile_set(t, x, y, v)`
- `g_tile_fill(t, x, y, w, h, v)`
- `g_tile_count(t, v)`
- `g_tile_load(rows)`
- `g_tile_random_free(t)`
- `g_tile_neighbors(t, x, y, v)`
- `g_tile_draw(t, size, colors)`
- `g_find_path(t, sx, sy, tx, ty)`

## timers and easing

- `g_timer(ms)`
- `g_timer_done(t)`
- `g_timer_reset(t)`
- `g_timer_left(t)`
- `g_timer_percent(t)`
- `g_every(t)`
- `g_ease_in(p)`
- `g_ease_out(p)`
- `g_ease_in_out(p)`
- `g_pingpong(v, length)`

## inventory and saves

- `g_inv_add(inv, item, n)`
- `g_inv_count(inv, item)`
- `g_inv_take(inv, item, n)`
- `g_save(path, data)`
- `g_load_save(path, fallback)`
- `g_high_score(path, score)`

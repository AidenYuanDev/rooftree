-- migrate:up

-- New resumes start in WenKai and Geist; those already saved keep their font
ALTER TABLE resume ALTER COLUMN font SET DEFAULT 'blog';

-- migrate:down

ALTER TABLE resume ALTER COLUMN font SET DEFAULT 'sans';
